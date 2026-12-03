using System.ComponentModel;
using System.Runtime.InteropServices;
using Corsa.Audio.Contracts;

namespace Corsa.Audio.Service;

/// <summary>Registers the ASP.NET host with SCM when launched by the installer.</summary>
public static class WindowsServiceBridge
{
    private const int ErrorFailedServiceControllerConnect = 1063;
    private const uint ServiceWin32OwnProcess = 0x00000010;
    private const uint ServiceStartPending = 0x00000002;
    private const uint ServiceRunning = 0x00000004;
    private const uint ServiceStopPending = 0x00000003;
    private const uint ServiceStopped = 0x00000001;
    private const uint ControlStop = 0x00000001;
    private const uint ControlShutdown = 0x00000005;

    private static WebApplication? _application;
    private static IntPtr _statusHandle;
    private static readonly ServiceMainDelegate ServiceMainCallback = ServiceMain;
    private static readonly HandlerDelegate HandlerCallback = HandleControl;

    public static bool TryRun(WebApplication application)
    {
        ArgumentNullException.ThrowIfNull(application);
        if (!OperatingSystem.IsWindows()) return false;
        _application = application;
        var serviceName = Marshal.StringToHGlobalUni(ProductIdentity.ServiceName);
        var table = new[]
        {
            new ServiceTableEntry { Name = serviceName, Main = Marshal.GetFunctionPointerForDelegate(ServiceMainCallback) },
            default(ServiceTableEntry)
        };
        try
        {
            if (StartServiceCtrlDispatcher(table)) return true;
            var error = Marshal.GetLastWin32Error();
            if (error == ErrorFailedServiceControllerConnect) return false;
            throw new Win32Exception(error, "StartServiceCtrlDispatcher failed.");
        }
        finally { Marshal.FreeHGlobal(serviceName); _application = null; }
    }

    private static void ServiceMain(int argc, IntPtr argv)
    {
        _statusHandle = RegisterServiceCtrlHandlerEx(ProductIdentity.ServiceName, HandlerCallback, IntPtr.Zero);
        if (_statusHandle == IntPtr.Zero) return;
        SetStatus(ServiceStartPending, 1, 5000);
        try
        {
            _application!.StartAsync().GetAwaiter().GetResult();
            SetStatus(ServiceRunning, 0, 0);
            _application.WaitForShutdownAsync().GetAwaiter().GetResult();
            SetStatus(ServiceStopped, 0, 0);
        }
        catch
        {
            SetStatus(ServiceStopped, 1, 0);
        }
    }

    private static uint HandleControl(uint control, uint eventType, IntPtr eventData, IntPtr context)
    {
        if (control is ControlStop or ControlShutdown)
        {
            SetStatus(ServiceStopPending, 1, 5000);
            _application?.Lifetime.StopApplication();
        }
        return 0;
    }

    private static void SetStatus(uint state, uint win32ExitCode, uint waitHint)
    {
        if (_statusHandle == IntPtr.Zero) return;
        var status = new ServiceStatus
        {
            Type = ServiceWin32OwnProcess,
            State = state,
            ControlsAccepted = state == ServiceRunning ? ControlStop | ControlShutdown : 0,
            Win32ExitCode = win32ExitCode,
            WaitHint = waitHint,
            CheckPoint = state is ServiceStartPending or ServiceStopPending ? 1u : 0u
        };
        SetServiceStatus(_statusHandle, ref status);
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct ServiceTableEntry { public IntPtr Name; public IntPtr Main; }

    [StructLayout(LayoutKind.Sequential)]
    private struct ServiceStatus
    {
        public uint Type, State, ControlsAccepted, Win32ExitCode, ServiceSpecificExitCode, CheckPoint, WaitHint;
    }

    [UnmanagedFunctionPointer(CallingConvention.Winapi)] private delegate void ServiceMainDelegate(int argc, IntPtr argv);
    [UnmanagedFunctionPointer(CallingConvention.Winapi)] private delegate uint HandlerDelegate(uint control, uint eventType, IntPtr eventData, IntPtr context);

    [DllImport("advapi32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern bool StartServiceCtrlDispatcher([In] ServiceTableEntry[] table);
    [DllImport("advapi32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern IntPtr RegisterServiceCtrlHandlerEx(string name, HandlerDelegate handler, IntPtr context);
    [DllImport("advapi32.dll", SetLastError = true)]
    private static extern bool SetServiceStatus(IntPtr handle, ref ServiceStatus status);
}
