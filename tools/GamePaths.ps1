# Shared discovery for source launchers and the panel's extracted scripts.
# LibraryRoots allows deterministic tests without reading machine settings.
function Find-UnhobbleXGameDirectory {
    param(
        [Parameter(Mandatory=$true)][ValidateSet('BL2','Arkham','ME','Mafia2','Mafia2Demo','Metro2033','MetroLL')][string]$Game,
        [string[]]$LibraryRoots
    )
    $definitions=@{
        BL2=@('Borderlands 2','Binaries\Win32','Borderlands2.exe','49520')
        Arkham=@('Batman Arkham Asylum GOTY','Binaries','ShippingPC-BmGame.exe','35140')
        ME=@('mirrors edge','Binaries','MirrorsEdge.exe','17410')
        Mafia2=@('Mafia II','pc','mafia2.exe','50130')
        Mafia2Demo=@('Mafia II - Public Demo','pc','mafia2.exe','50280')
        Metro2033=@('Metro 2033','','metro2033.exe','43110')
        MetroLL=@('Metro Last Light','','MetroLL.exe','43160')
    }
    $definition=$definitions[$Game]
    $roots=[Collections.Generic.List[string]]::new()
    $candidates=[Collections.Generic.List[string]]::new()
    if($PSBoundParameters.ContainsKey('LibraryRoots')) {
        foreach($library in $LibraryRoots){if($library){$roots.Add($library)}}
    } else {
        foreach($key in @('HKCU:\Software\Valve\Steam','HKLM:\SOFTWARE\WOW6432Node\Valve\Steam')) {
            $entry=Get-ItemProperty -LiteralPath $key -ErrorAction SilentlyContinue
            $steam=if($entry.SteamPath){$entry.SteamPath}else{$entry.InstallPath}
            if($steam){
                $roots.Add($steam)
                $vdf=Join-Path $steam 'steamapps\libraryfolders.vdf'
                if(Test-Path -LiteralPath $vdf){
                    foreach($match in [regex]::Matches([IO.File]::ReadAllText($vdf),'"path"\s*"([^\"]+)"')){
                        $roots.Add($match.Groups[1].Value.Replace('\\','\'))
                    }
                }
            }
        }
        foreach($key in @('HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\Steam App ', 'HKLM:\SOFTWARE\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall\Steam App ')) {
            $entry=Get-ItemProperty -LiteralPath ($key+$definition[3]) -ErrorAction SilentlyContinue
            if($entry.InstallLocation){$candidates.Add([IO.Path]::Combine($entry.InstallLocation,$definition[1]))}
        }
        # the panel's own list (it publishes its data folder in UNHOBBLEX_DATA; a source checkout keeps it beside tools\UnhobbleX\UnhobbleX.exe),
        # then the AppData lists of versions before 2026-12-10
        $lists=@()
        if($env:UNHOBBLEX_DATA -and [IO.Path]::IsPathRooted($env:UNHOBBLEX_DATA)){
            $lists+=Join-Path ([IO.Path]::GetFullPath($env:UNHOBBLEX_DATA)) 'folders.txt'
        } else {
            $root=Split-Path -Parent $PSScriptRoot
            if((Split-Path -Leaf $root) -eq 'UnhobbleX-files'){
                $lists+=Join-Path (Split-Path -Parent $root) 'UnhobbleX-data\folders.txt'
            } else {
                $lists+=Join-Path $PSScriptRoot 'UnhobbleX\UnhobbleX-data\folders.txt'
                $lists+=Join-Path $root 'dist\UnhobbleX-data\folders.txt'
            }
        }
        foreach($list in @('UnhobbleX\folders.txt','FixPhysx\folders.txt')){$lists+=Join-Path ([Environment]::GetFolderPath('ApplicationData')) $list}
        foreach($path in $lists){
            if(Test-Path -LiteralPath $path){foreach($folder in Get-Content -LiteralPath $path -Encoding UTF8){if($folder.Trim()){$candidates.Add($folder.Trim())}}}
        }
        $programFiles=[Environment]::GetFolderPath('ProgramFilesX86')
        if($programFiles){$roots.Add((Join-Path $programFiles 'Steam'))}
    }
    foreach($library in $roots){$candidates.Add([IO.Path]::Combine($library,'steamapps\common',$definition[0],$definition[1]))}
    foreach($candidate in $candidates){
        $exe=[IO.FileInfo]::new([IO.Path]::Combine($candidate,$definition[2]))
        if(!$exe.Exists){continue}
        if($Game -in @('Mafia2','Mafia2Demo')){
            $demo=$exe.Length -eq 24942232 -and (Get-FileHash -LiteralPath $exe.FullName).Hash -eq '735D0F17C85A45070F6D83B255C0DBEFAF670BD795D121427BBC633D69E226D9'
            if($Game -eq 'Mafia2Demo' -and !$demo){continue}
            if($Game -eq 'Mafia2' -and ($demo -or ($exe.Directory.Name -eq 'pc' -and $exe.Directory.Parent.Name -eq $definitions.Mafia2Demo[0]))){continue}
        }
        return [IO.Path]::GetFullPath($candidate)
    }
    throw 'Game not found. Supply -GameDirectory, or add its folder in the control panel.'
}
