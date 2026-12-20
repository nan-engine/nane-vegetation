# Common Windows harness for the interactive Studio smoke test and fixed-camera runs.
# The MCP client and the renderer share one lifetime.
function Invoke-Mcp {
    param(
        [int]$Id,
        [string]$Method,
        $Params
    )
    $msg = [ordered]@{
        jsonrpc = "2.0"
        id = $Id
        method = $Method
    }
    if ($null -ne $Params) {
        $msg.params = $Params
    }
    $line = ($msg | ConvertTo-Json -Depth 12 -Compress)
    $stdin.WriteLine($line)

    $deadline = [DateTime]::UtcNow.AddSeconds(30)
    while ([DateTime]::UtcNow -lt $deadline) {
        $readTask = $proc.StandardOutput.ReadLineAsync()
        while (-not $readTask.Wait(200)) {
            if ($proc.HasExited) {
                throw "Process exited unexpectedly with code $($proc.ExitCode)"
            }
            if ([DateTime]::UtcNow -ge $deadline) {
                throw "Timed out waiting for response to $Method (id=$Id)"
            }
        }
        $raw = $readTask.Result
        if ($null -eq $raw) {
            throw "EOF on stdout waiting for $Method (id=$Id)"
        }
        if ([string]::IsNullOrWhiteSpace($raw)) {
            continue
        }
        $obj = $raw | ConvertFrom-Json
        if ($obj.PSObject.Properties["id"] -and [int]$obj.id -eq $Id) {
            if ($obj.PSObject.Properties["error"] -and $null -ne $obj.error) {
                throw "JSON-RPC error for ${Method}: $($obj.error | ConvertTo-Json -Compress)"
            }
            return $obj.result
        }
    }
    throw "Timed out waiting for response to $Method"
}

function Send-Notification {
    param([string]$Method)
    $line = (@{ jsonrpc = "2.0"; method = $Method } | ConvertTo-Json -Compress)
    $stdin.WriteLine($line)
}

function Call-Tool {
    param(
        [int]$Id,
        [string]$Name,
        $Arguments
    )
    $res = Invoke-Mcp -Id $Id -Method "tools/call" -Params ([ordered]@{
        name = $Name
        arguments = if ($null -eq $Arguments) { @{} } else { $Arguments }
    })
    if ($res.PSObject.Properties["isError"] -and $res.isError -eq $true) {
        throw "Tool '$Name' returned isError=true: $($res.content[0].text)"
    }
    return $res
}

function Wait-VegetationPreview {
    param([int]$Id)
    $timeout = [DateTime]::UtcNow.AddSeconds(80)
    do {
        $state = (Call-Tool -Id $Id -Name "veg.get_state" -Arguments @{}).content[0].text | ConvertFrom-Json
        if (!$state.preview.pending) { return $state }
        Start-Sleep -Milliseconds 50
    } while ([DateTime]::UtcNow -lt $timeout)
    throw "Preview did not settle for request $Id."
}

function Remove-VegetationSessionDirectory {
    param([System.IO.DirectoryInfo]$Directory)
    foreach ($entry in $Directory.EnumerateFileSystemInfos()) {
        if (($entry.Attributes -band [IO.FileAttributes]::Directory) -and
            !($entry.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
            Remove-VegetationSessionDirectory -Directory $entry
        } else {
            # FileSystemInfo.Delete on a link removes the link itself.
            $entry.Delete()
        }
    }
    $Directory.Delete()
}

function Invoke-VegetationStudioSession {
    param(
        [Parameter(Mandatory)][string]$ExePath,
        [Parameter(Mandatory)][scriptblock]$Body,
        [int]$Width = 1280,
        [int]$Height = 720,
        [ValidateSet('default','on','off')][string]$Mesh = 'default',
        [switch]$Validation
    )

    $psi = [System.Diagnostics.ProcessStartInfo]::new()
    $psi.FileName = (Resolve-Path -LiteralPath $ExePath).Path
    $valFlag = if ($Validation) { "--validation" } else { "--no-validation" }
    $psi.Arguments = "--mcp-stdio $valFlag --width $Width --height $Height"
    if ($Mesh -ne 'default') { $psi.Arguments += " --mesh-shaders $Mesh" }
    $psi.UseShellExecute = $false
    $psi.WindowStyle = [System.Diagnostics.ProcessWindowStyle]::Hidden
    $psi.RedirectStandardInput = $true
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $psi.CreateNoWindow = $true
    $psi.StandardOutputEncoding = [System.Text.Encoding]::UTF8
    $psi.StandardErrorEncoding = [System.Text.Encoding]::UTF8

    $tempBase = [IO.Path]::GetFullPath([IO.Path]::GetTempPath())
    $leaf = "nveg-" + [Guid]::NewGuid().ToString("N").Substring(0,16)
    $tempRoot = [IO.Path]::GetFullPath((Join-Path $tempBase $leaf))
    $psi.WorkingDirectory = $tempRoot
    $psi.EnvironmentVariables["NANE_PROJECT_REGISTRY"] = Join-Path $tempRoot "registry.json"
    $psi.EnvironmentVariables["TEMP"] = $tempRoot
    $psi.EnvironmentVariables["TMP"] = $tempRoot
    $proc = [System.Diagnostics.Process]::new()
    $created = $false
    $started = $false
    $stdin = $null
    try {
        New-Item -ItemType Directory -Path $tempRoot | Out-Null
        $created = $true
        $proc.StartInfo = $psi
        $started = $proc.Start()
        if (!$started) { throw "Failed to start $ExePath" }
        $stdin = [IO.StreamWriter]::new($proc.StandardInput.BaseStream, [Text.UTF8Encoding]::new($false))
        $stdin.AutoFlush = $true
        $stderrTask = $proc.StandardError.ReadToEndAsync()
        $init = Invoke-Mcp -Id 1 -Method "initialize" -Params ([ordered]@{
            protocolVersion = "2025-11-25"
            capabilities = @{}
            clientInfo = @{ name = "veg_studio_checks"; version = "1.0.0" }
        })
        if ($init.protocolVersion -ne "2025-11-25") { throw "Unexpected protocolVersion $($init.protocolVersion)" }
        Send-Notification -Method "notifications/initialized"

        $result = & $Body $tempRoot

        $null = Call-Tool -Id 2147483646 -Name "engine.quit" -Arguments @{}
        $stdin.Close()
        if (!$proc.WaitForExit(15000)) { throw "Studio did not exit within 15 seconds after engine.quit." }
        $stderrText = $stderrTask.GetAwaiter().GetResult()
        if ($proc.ExitCode -ne 0) { throw "Studio exited with code $($proc.ExitCode).`n$stderrText" }
        if ($stderrText -match "validation layer:|VK_ERROR_|VUID-|ERROR: AddressSanitizer") {
            throw "Studio reported a runtime error.`n$stderrText"
        }
        $result
    }
    finally {
        try {
            if ($started -and !$proc.HasExited) {
                $proc.Kill()
                $proc.WaitForExit()
            }
            if ($null -ne $stdin) { $stdin.Dispose() }
        }
        finally {
            $proc.Dispose()
            if ($created -and (Test-Path -LiteralPath $tempRoot)) {
                $resolved = Get-Item -LiteralPath $tempRoot -Force
                if ($resolved.FullName -ne $tempRoot -or $resolved.Name -ne $leaf -or
                    $resolved.Name -notmatch '^nveg-[0-9a-f]{16}$' -or
                    ($resolved.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
                    throw "Unexpected session directory $tempRoot"
                }
                Remove-VegetationSessionDirectory -Directory $resolved
                if (Test-Path -LiteralPath $tempRoot) { throw "Failed to remove $tempRoot" }
            }
        }
    }
}
