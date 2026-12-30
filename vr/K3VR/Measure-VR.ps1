[CmdletBinding()]
param([string]$Log="$PSScriptRoot\Local\play.log", [int]$Last=0)
$ErrorActionPreference='Stop'
if(!(Test-Path -LiteralPath $Log)){throw "Missing log. Run one of the Play launchers first."}
$runtime=$size=$source=$null
$reports=@(foreach($line in [IO.File]::ReadLines($Log)){
    if($line -match 'K3VR: runtime (.+)'){$runtime=$Matches[1]}
    if($line -match 'K3VR: per eye (\d+x\d+)'){$size=$Matches[1]}
    if($line -match 'K3VR: projection source (\d+x\d+) twin=1'){$source=$Matches[1]}
    if($line -match 'K3VR: game ([\d.]+)/s unique ([\d.]+)/s XR ([\d.]+)/s, projection stereo=1 .*focused=1'){
        [pscustomobject]@{ Game=[double]$Matches[1]; Unique=[double]$Matches[2]; XR=[double]$Matches[3] }
    }
})
if(!$runtime){Write-Warning 'No OpenXR runtime was recorded. Verify the active runtime and headset connection.'}
if(!$size){Write-Warning 'No stereo swapchain was recorded.'}
Write-Host "Runtime $runtime   Eye image $size   Packed source $source"
if($Last -gt 0){$reports=@($reports | Select-Object -Last $Last)}
if(!$reports.Count){
    Write-Warning 'No focused stereo gameplay samples yet. Enter a level and look around for at least 30 seconds. Cinema mode is excluded.'
    return
}
Write-Host "Focused stereo gameplay, $($reports.Count) samples of about 3 seconds each."
foreach($key in 'Game','Unique','XR'){
    $stats=$reports | Measure-Object -Property $key -Average -Minimum -Maximum
    [pscustomobject]@{Counter=$key; Mean=[math]::Round($stats.Average,1); Low=$stats.Minimum; High=$stats.Maximum}
}
Write-Host 'Game = produced frames/s. Unique = fresh frames sent to XR/s. XR includes repeated images.'
Write-Host 'The headset and streamer can drop additional frames. Check their statistics separately.'
