using System.Globalization;

namespace Corsa.Audio.Service;

public static class BluetoothAddress
{
    public static string Normalize(string value)
    {
        ArgumentException.ThrowIfNullOrWhiteSpace(value);
        var normalized = new string(value.Where(Uri.IsHexDigit).Select(char.ToUpperInvariant).ToArray());
        if (normalized.Length != 12 || !normalized.All(Uri.IsHexDigit))
            throw new ArgumentException("Bluetooth BD_ADDR must contain exactly 12 hexadecimal digits.", nameof(value));
        return normalized;
    }
}
