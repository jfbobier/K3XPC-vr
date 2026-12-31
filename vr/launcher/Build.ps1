$ErrorActionPreference='Stop'
$src=$PSScriptRoot
$ref=Join-Path ${env:ProgramFiles(x86)} 'Reference Assemblies\Microsoft\Framework\.NETFramework\v4.8'
if(!(Test-Path "$ref\mscorlib.dll")){
$ref=(Get-ChildItem "$env:USERPROFILE\.nuget\packages\microsoft.netframework.referenceassemblies.net48" -Filter mscorlib.dll -File -Recurse -ErrorAction SilentlyContinue | Where-Object { $_.Directory.Name -eq 'v4.8' } | Select-Object -First 1).Directory.FullName
}
if(!$ref){throw 'Install the .NET Framework 4.8 developer pack or Microsoft.NETFramework.ReferenceAssemblies.net48'}
$ref
$target=Join-Path $src '..\..\build\launcher'
[void][IO.Directory]::CreateDirectory($target)
$exe="$target\Killzone VR Settings.exe"
$arguments=@('/nologo','/noconfig','/nostdlib+','/target:winexe','/platform:anycpu','/optimize+','/utf8output','/codepage:65001',"/out:$exe")
foreach($dll in 'mscorlib','System','System.Core','System.Drawing','System.Windows.Forms'){$arguments+="/reference:$ref\$dll.dll"}
$arguments+="$src\Launcher.cs"
& "$env:windir\Microsoft.NET\Framework64\v4.0.30319\csc.exe" @arguments
if($LASTEXITCODE){throw 'Compilation failed'}
Copy-Item "$src\Launcher.exe.config" "$exe.config" -Force
Get-Item $exe|Format-Table Name,Length
$src=$target
$target=Join-Path $src ("ui-check-"+[guid]::NewGuid().ToString("N").Substring(0,6))
foreach($n in 2,3){
    $dir=Join-Path $target "Killzone$($n)_PC\K$($n)VR"
    [void][IO.Directory]::CreateDirectory($dir)
    if($n -eq 3){
        Copy-Item -LiteralPath "$PSScriptRoot\..\K3VR\Play.ps1" -Destination "$dir\Play.ps1"
    }else{
        [IO.File]::WriteAllText("$dir\Play.ps1",'# KZ_VR_AIM K2VR_PAIR')
    }
}
[IO.File]::WriteAllText("$target\.verify-launcher",'')
$argsList=@('--verify',('"' + $target + '"'),('"' + $src + '\preview.png"'))
$p=Start-Process -WindowStyle Hidden -FilePath "$src\Killzone VR Settings.exe" -ArgumentList $argsList -Wait -PassThru
if($p.ExitCode){Get-Content "$src\preview.png.err" -Tail 4;exit $p.ExitCode}
Get-Item "$src\preview.png"|Format-Table Name,Length;Get-ChildItem $target -Recurse -Filter VRSettings.ini |ForEach-Object {Get-Content $_.FullName}
