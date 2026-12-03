namespace Corsa.Audio.Service;

/// <summary>Retries a failed worker launch a finite number of times before declaring degradation.</summary>
public sealed class WorkerRestartLoop
{
    private readonly TimeSpan _retryDelay;
    private readonly int _maximumAttempts;

    public WorkerRestartLoop(TimeSpan retryDelay, int maximumAttempts)
    {
        if (retryDelay < TimeSpan.Zero) throw new ArgumentOutOfRangeException(nameof(retryDelay));
        if (maximumAttempts < 1) throw new ArgumentOutOfRangeException(nameof(maximumAttempts));
        _retryDelay = retryDelay;
        _maximumAttempts = maximumAttempts;
    }

    /// <summary>Returns after a ready worker starts, or after the bounded launch budget is exhausted.</summary>
    public async Task<bool> RecoverAsync(Func<CancellationToken, Task> startWorkerAsync, CancellationToken cancellationToken = default)
    {
        ArgumentNullException.ThrowIfNull(startWorkerAsync);
        for (var attempt = 1; attempt <= _maximumAttempts; attempt++)
        {
            cancellationToken.ThrowIfCancellationRequested();
            try
            {
                await startWorkerAsync(cancellationToken).ConfigureAwait(false);
                return true;
            }
            catch (OperationCanceledException) when (cancellationToken.IsCancellationRequested)
            {
                throw;
            }
            catch (Exception) when (attempt < _maximumAttempts)
            {
                if (_retryDelay > TimeSpan.Zero) await Task.Delay(_retryDelay, cancellationToken).ConfigureAwait(false);
            }
            catch (Exception)
            {
                return false;
            }
        }
        return false;
    }
}
