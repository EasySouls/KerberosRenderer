# Shared helpers for talking to a running Kerberos editor automation endpoint.

function Send-KbrCommand {
    param(
        [Parameter(Mandatory = $true)][int]$Port,
        [Parameter(Mandatory = $true)][string]$Command,
        [object]$Arguments = @{},
        [int]$TimeoutMilliseconds = 120000
    )

    $request = @{
        id = 1
        cmd = $Command
        args = $Arguments
    } | ConvertTo-Json -Depth 32 -Compress

    $client = New-Object System.Net.Sockets.TcpClient
    try {
        $client.Connect('127.0.0.1', $Port)
        $client.ReceiveTimeout = $TimeoutMilliseconds
        $client.SendTimeout = $TimeoutMilliseconds

        $stream = $client.GetStream()
        $writer = New-Object System.IO.StreamWriter($stream, [System.Text.Encoding]::UTF8)
        $writer.NewLine = "`n"
        $writer.AutoFlush = $true
        $writer.WriteLine($request)

        $reader = New-Object System.IO.StreamReader($stream, [System.Text.Encoding]::UTF8)
        $line = $reader.ReadLine()
        if ([string]::IsNullOrWhiteSpace($line)) {
            throw "Automation endpoint closed the connection without a response."
        }

        $response = $line | ConvertFrom-Json
        if (-not $response.ok) {
            throw "Automation command '$Command' failed: $($response.error)"
        }
        return $response.result
    }
    finally {
        $client.Close()
    }
}

function Wait-KbrReady {
    param(
        [Parameter(Mandatory = $true)][System.Diagnostics.Process]$Process,
        [Parameter(Mandatory = $true)][string]$PortFile,
        [int]$TimeoutSeconds = 180
    )

    $deadline = (Get-Date).AddSeconds($TimeoutSeconds)
    while ((Get-Date) -lt $deadline) {
        if ($Process.HasExited) {
            throw "KerberosEditor exited before the automation endpoint became ready (exit code $($Process.ExitCode))."
        }

        if (Test-Path -LiteralPath $PortFile) {
            try {
                $info = Get-Content -LiteralPath $PortFile -Raw | ConvertFrom-Json
                if ($info.ready -and $info.port) {
                    return [int]$info.port
                }
            }
            catch {
                # The file may still be mid-write.
            }
        }

        Start-Sleep -Milliseconds 250
    }

    throw "Timed out waiting for the automation endpoint (port file: $PortFile)."
}

function Invoke-KbrBenchmark {
    param(
        [Parameter(Mandatory = $true)][int]$Port,
        [Parameter(Mandatory = $true)][hashtable]$StartArguments,
        [int]$TimeoutSeconds = 600
    )

    $null = Send-KbrCommand -Port $Port -Command 'benchmark.start' -Arguments $StartArguments
    $deadline = (Get-Date).AddSeconds($TimeoutSeconds)

    while ((Get-Date) -lt $deadline) {
        $status = Send-KbrCommand -Port $Port -Command 'benchmark.status'
        if (-not $status.running) {
            if ($status.state -eq 'error') {
                throw "Benchmark failed: $($status.lastError)"
            }
            if ($status.state -ne 'done') {
                throw "Benchmark ended in unexpected state '$($status.state)'."
            }
            return Send-KbrCommand -Port $Port -Command 'benchmark.result'
        }
        Start-Sleep -Milliseconds 200
    }

    $null = Send-KbrCommand -Port $Port -Command 'benchmark.cancel' -Arguments @{ reason = 'driver timeout' }
    throw "Benchmark timed out after $TimeoutSeconds seconds."
}
