[CmdletBinding()]
param(
    [ValidateRange(-180,180)][double]$Yaw=0,
    [ValidateRange(-85,85)][double]$Pitch=0,
    [ValidateRange(-90,90)][double]$Roll=0,
    [switch]$Fire,
    [ValidateSet('Right','Left')][string]$Hand,
    [ValidateRange(-85,85)][double]$HandYaw=0,
    [ValidateRange(-85,85)][double]$HandPitch=0,
    [ValidateSet('Left','Right')][string]$Stick,
    [ValidateRange(-1.0,1.0)][double]$StickX=0,
    [ValidateRange(-1.0,1.0)][double]$StickY=0,
    [ValidateRange(1,5000)][int]$Milliseconds=500
)
$ErrorActionPreference='Stop'
$dir="$PSScriptRoot\Local\sim"
if(!(Test-Path $dir)){throw 'Launch Play Simulator first.'}
$rad=[math]::PI/180
$pose=@{x=0;y=1.7;z=0;yaw=-$Yaw*$rad;pitch=$Pitch*$rad;roll=$Roll*$rad}
function Send-SimulatorCommand([string]$Name,[string]$Text){
    $dst=Join-Path $dir ($Name + '.json')
    $tmp=Join-Path $dir ($Name + '.' + [guid]::NewGuid().ToString('N') + '.tmp')
    [IO.File]::WriteAllText($tmp,$Text,[Text.Encoding]::ASCII)
    for($n=0;$n -lt 100;$n++){
        try {
            if(!(Test-Path -LiteralPath $dst)){[IO.File]::Move($tmp,$dst);return}
        }catch [IO.IOException] {}
        Start-Sleep -Milliseconds 25
    }
    [IO.File]::Delete($tmp)
    throw "Simulator did not consume the last $Name command. Check that Play Simulator is running."
}
if((!$Stick -and !$Hand) -or $PSBoundParameters.ContainsKey('Yaw') -or $PSBoundParameters.ContainsKey('Pitch') -or $PSBoundParameters.ContainsKey('Roll')){
    Send-SimulatorCommand 'head_pose_command' ($pose | ConvertTo-Json -Compress)
}
if($Stick){
    $controller=@{hand=[int]($Stick -eq 'Right'); stickX=$StickX; stickY=$StickY; stickMs=$Milliseconds}
    Send-SimulatorCommand 'controller_pose_command' ($controller | ConvertTo-Json -Compress)
}
if($Hand -or $Fire){
    $id=[int]($Hand -ne 'Left')
    $point=@{hand=$id;posX=($id-0.5)*0.4;posY=-0.25;posZ=-0.42;yaw=-$HandYaw*$rad;pitch=$HandPitch*$rad;trigger=0}
    Send-SimulatorCommand 'controller_pose_command' ($point | ConvertTo-Json -Compress)
    if($Fire){
        Start-Sleep -Milliseconds 350
        $point.trigger=1
        Send-SimulatorCommand 'controller_pose_command' ($point | ConvertTo-Json -Compress)
        Start-Sleep -Milliseconds 230
        $point.trigger=0
        Send-SimulatorCommand 'controller_pose_command' ($point | ConvertTo-Json -Compress)
    }
}
