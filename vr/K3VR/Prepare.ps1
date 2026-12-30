param([string]$GameRoot, [string]$Target)
$ErrorActionPreference='Stop'
$from=(Resolve-Path -LiteralPath "$GameRoot\game").Path
$disc="$Target\Data\Disc\PS3_GAME"
$patch="$Target\Data\BCES01007"
function Add-GameFile([string]$item,[string]$destination) {
    if(Test-Path -LiteralPath $destination){return}
    [IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($destination)) | Out-Null
    try { New-Item -ItemType HardLink -Path $destination -Target $item -ErrorAction Stop | Out-Null }
    catch { Copy-Item -LiteralPath $item -Destination $destination }
}
Add-GameFile "$from\main\PARAM.SFO" "$disc\PARAM.SFO"
Add-GameFile "$from\main\USRDIR\data_ps3.psarc.dec" "$disc\USRDIR\data_ps3.psarc"
Add-GameFile "$from\EBOOT.elf" "$patch\USRDIR\EBOOT.elf"
Add-GameFile "$from\hdd0\game\BCES01007\USRDIR\added_data_ps3.psarc.edat.dec" "$patch\USRDIR\added_data_ps3.psarc"
if(Test-Path "$from\patch\PARAM.SFO"){ Add-GameFile "$from\patch\PARAM.SFO" "$patch\PARAM.SFO" }
foreach($p in Get-ChildItem "$from\patch\USRDIR" -Directory -Filter "patch_data*"){
 if(!(Test-Path "$patch\USRDIR\$($p.Name)")) { Copy-Item -LiteralPath $p.FullName -Destination "$patch\USRDIR" -Recurse }
}
if(!(Test-Path "$patch\TROPDIR")){Copy-Item -LiteralPath "$from\patch\TROPDIR" -Destination "$patch" -Recurse}
$movies="$from\main\USRDIR\MOVIES"
if(!(Test-Path -LiteralPath $movies)){
    Write-Warning 'No MOVIES directory. Story playback may fail.'
    return
}
foreach($f in Get-ChildItem -LiteralPath $movies -File -Recurse){
    $rel=$f.FullName.Substring($movies.Length+1)
    if($rel.EndsWith('.dec')){$rel=$rel.Substring(0,$rel.Length-4)}
    elseif(Test-Path -LiteralPath ($f.FullName+".dec")){continue}
    $fh=$f.OpenRead()
    try { $buf=New-Object byte[] 4; [void]$fh.Read($buf,0,4) } finally { $fh.Dispose() }
    if([Text.Encoding]::ASCII.GetString($buf,0,3) -eq "NPD"){continue}
    Add-GameFile $f.FullName "$disc\USRDIR\MOVIES\$rel"
}
Get-ChildItem "$disc\USRDIR\MOVIES" -File -Recurse | Group-Object Extension | Format-Table Count,Name
