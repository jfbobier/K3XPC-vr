[CmdletBinding()]
param(
    [ValidateSet('Simulator','Headset','5090')][string]$Mode='Simulator',
    [ValidateSet('Head','Right','Left')][string]$Aim='Head',
    [string]$GameRoot=$null,
    [int]$Height=0,[int]$EyeWidth=0,[int]$Rate=0,
    [ValidateRange(80,135)][int]$Fov=110,
    [switch]$FullWidth,[switch]$FitView,[switch]$AutoIPD,
    [ValidateRange(40,80)][int]$IPD,
    [switch]$FullEyes,[switch]$Cinema,[switch]$SwapEyes,[switch]$SetupOnly,[switch]$Rebuild,
    [switch]$TestInput,[switch]$Mute
)
$ErrorActionPreference='Stop'
if($FullWidth -and $FullEyes){throw 'Choose -FullWidth or -FullEyes, one at a time.'}
$here=$PSScriptRoot
if(!$GameRoot){$GameRoot=Split-Path -Parent $here}
$root="$here\Local"
$engine="$here\Engine"
$profileName=if($TestInput){"simtest"}else{"userdata"}
$user="$root\$profileName"
$module="$root\game\k3xpc_game.dll"
$cache="$engine\userdata\gpu"
$elf='Data\BCES01007\USRDIR\EBOOT.elf'
$exe="$engine\K3XPC.exe"
$sim="$root\sim"
if(!(Test-Path -LiteralPath $exe)){throw 'Extract the whole K3VR folder before starting.'}
foreach($folder in @($root,$user,$sim,$cache)){[void][IO.Directory]::CreateDirectory($folder)}
$required=@($elf,'Data\BCES01007\TROPDIR','Data\BCES01007\USRDIR\added_data_ps3.psarc',
    'Data\BCES01007\USRDIR\patch_data_ps3_sp','Data\BCES01007\USRDIR\patch_data_ps3_mp',
    'Data\Disc\PS3_GAME\USRDIR\data_ps3.psarc','Data\Disc\PS3_GAME\PARAM.SFO')
$missing=@($required | Where-Object {!(Test-Path -LiteralPath "$root\$_")})
if($missing.Count){
    if(!(Test-Path -LiteralPath "$GameRoot\game\EBOOT.elf")){
        throw "Game data is missing. See K3VR\README.md for the two layouts. Expected $GameRoot\game\EBOOT.elf or $root\$($missing[0])"
    }
    Write-Host 'Preparing local game data. Files on other drives will be copied.'
    & "$here\Prepare.ps1" -GameRoot $GameRoot -Target $root
    foreach($rel in $required){
        if(!(Test-Path -LiteralPath "$root\$rel")){throw "Missing game file or directory $root\$rel"}
    }
}
$env:KZ_DISC="$root\Data\Disc"
$env:KZ_ADDED_DATA="$root\Data\BCES01007\USRDIR\added_data_ps3.psarc"
$env:KZ_GPU_CACHE=$cache
$env:KZ_KNOWN_PIPELINES="$root\game\shaders\pipelines_known.bin"
$env:KZ_GAME_MODULE=$module
function Start-K3Process([string]$Arguments,[string]$Name){
    $log="$root\$Name.log"
    if(Test-Path -LiteralPath $log){Copy-Item -LiteralPath $log -Destination "$root\$Name.previous.log" -Force}
    $p=New-Object System.Diagnostics.Process
    $p.StartInfo.FileName=$exe
    $p.StartInfo.Arguments=$Arguments
    $p.StartInfo.WorkingDirectory=$root
    $p.StartInfo.UseShellExecute=$false
    $p.StartInfo.RedirectStandardOutput=$true
    $p.StartInfo.RedirectStandardError=$true
    $p.StartInfo.CreateNoWindow=$true
    $stdout=$stderr=$null
    try {
        $stdout=[IO.File]::Open("$root\$Name.stdout.txt",'Create','Write','ReadWrite')
        $stderr=[IO.File]::Open($log,'Create','Write','ReadWrite')
        if(!$p.Start()){throw "Cannot start $exe"}
        $a=$p.StandardOutput.BaseStream.CopyToAsync($stdout)
        $b=$p.StandardError.BaseStream.CopyToAsync($stderr)
        if($Name -eq 'build'){
            while(!$p.WaitForExit(10000)){Get-Content -LiteralPath "$root\build.stdout.txt" -Tail 1}
        }
        $p.WaitForExit()
        $code=$p.ExitCode
        $a.Wait()
        $b.Wait()
    } finally {
        if($stdout){$stdout.Dispose()}
        if($stderr){$stderr.Dispose()}
        $p.Dispose()
    }
    if($code -ne 0) {
        Get-Content -LiteralPath $log -Tail 8
        Get-Content -LiteralPath "$root\$Name.stdout.txt" -Tail 2
        throw "K3XPC exited with code $code. See $log"
    }
    Write-Host "K3XPC $Name exited normally."
}
$stamp=Get-Item -LiteralPath "$root\game\k3xpc_game.stamp" -ErrorAction SilentlyContinue
if($Rebuild -or !$stamp -or $stamp.Length -lt 64 -or !(Test-Path $module) -or !(Test-Path $env:KZ_KNOWN_PIPELINES)){
    Write-Host 'Building your game and preparing shaders. This can take several minutes.'
    Start-K3Process "--build-game $elf game" 'build'
}
if($SetupOnly){Write-Host 'Local game module and shaders are ready.';return}
if(!$Height){$Height=if($Mode -eq '5090'){2160}elseif($Mode -eq 'Headset'){1440}else{540}}
if(!$EyeWidth){$EyeWidth=if($Mode -eq '5090'){3840}elseif($Mode -eq 'Headset'){2560}else{960}}
if(!$Rate){$Rate=if($Mode -eq '5090'){100}elseif($Mode -eq 'Headset'){90}else{60}}
if($Height -notin @(360,480,540,720,900,1080,1440,2160) -or $Rate -notin @(-1,30,45,60,75,90,100,120) -or $EyeWidth -lt 640 -or $EyeWidth -gt 4096){throw 'Unsupported resolution or frame rate. See README.md.'}
if(!(Test-Path "$user\port_settings.txt")){
    @('display 0','aspect 1','motion_blur 0','depth_of_field 0','film_grain 0','vignette 0','weapon_fov 85','aim_fov 90','cut_fps 30') | Set-Content -LiteralPath "$user\port_settings.txt" -Encoding ascii
}
$env:KZ_STEREO="$root\stereo.txt"
Set-Content -LiteralPath $env:KZ_STEREO -Encoding ascii -Value '1'
$env:KZ_VR_AIM=@{Head='0';Right='1';Left='2'}[$Aim]
$env:KZ_HEIGHT="$Height"
$env:KZ_ASPECT='1'
$env:KZ_FPS="$Rate"
$env:KZ_DISPLAY_SYNC="0"
$env:KZ_FOCUS='1'
$env:KZ_FAST_START='1'
$env:KZ_LOG_TIME='1'
$env:K3VR='1'
$env:K3VR_WIDE=[string][int]$FullWidth.IsPresent
$env:K3VR_AUTO_IPD=[string][int]$AutoIPD.IsPresent
$env:K3VR_IPD=if($PSBoundParameters.ContainsKey('IPD')){"$IPD"}else{'0'}
$env:KZ_VR_LENS=[string][int]$FitView.IsPresent
$env:K3VR_FULL=[string][int]$FullEyes.IsPresent
$env:K3VR_FOV="$Fov"
$env:K3VR_WIDTH="$EyeWidth"
$env:K3VR_SWAP=[string][int]$SwapEyes.IsPresent
$env:K3VR_CINEMA=[string][int]$Cinema.IsPresent
if($Mute){$env:KZ_MUTE='1'}
if($Mode -eq 'Simulator'){
    $env:KZ_POST_HEIGHT='0'
    $env:KZ_MSAA='1'
    $env:SIMXR_DATA_DIR=$sim
    $env:XR_RUNTIME_JSON="$here\Simulator\openxr_simulator.json"
    if(!(Test-Path "$sim\settings.json")){Set-Content -LiteralPath "$sim\settings.json" -Value '{"view_mode":"both","layout":"side_by_side","window_width":1120,"window_height":620,"preview_fps":90,"show_stats":false,"full_render":false,"headset_profile":"quest3"}' -Encoding ascii}
    if($TestInput){
        $env:KZ_PAD_LIVE="$sim\pad.txt"
        $env:KZ_KBM_LIVE="$sim\keys.txt"
        $env:KZ_COOP_LOG='1'
        $env:KZ_PAD_CHECK='1'
        Set-Content -LiteralPath $env:KZ_PAD_LIVE -Encoding ascii -Value ''
        Set-Content -LiteralPath $env:KZ_KBM_LIVE -Encoding ascii -Value ''
    }
} else {
    Write-Host 'Using the active Windows OpenXR runtime. Connect the headset before starting.'
    if($Mode -eq '5090'){$env:KZ_POST_HEIGHT='2160'}
}
$sampling=if($FullWidth){'Full width'}elseif($FullEyes){'Supersampling'}else{'Packed stereo'}
Write-Host "K3VR $Mode. $sampling. Game height $Height. Requested eye width $EyeWidth. Game rate $Rate. F7 recenters."
Write-Host "Log file $root\play.log"
Start-K3Process "$elf $profileName" 'play'
