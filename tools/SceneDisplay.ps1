# Shared display profiles for protected scenes. Normal Play never calls this.
function Get-UnhobbleXSceneLimit([int]$Seconds,[int]$Minimum) {
    if($Seconds -eq 0){return 0} # Explicitly disabled, never raised to a route minimum.
    return [Math]::Max($Seconds,$Minimum)
}
function Test-UnhobbleXSceneProcessActive($Process) {
    # A retained, terminated process can remain enumerable with no threads and
    # unreadable HasExited/Path properties. It is not a running game.
    try { return ($Process.Threads.Count -gt 0 -and -not $Process.HasExited) }
    catch { return $true } # An inspection failure cannot establish that it stopped.
}
function Test-UnhobbleXSceneGameRunning([string]$Name) {
    $active=$false
    foreach($process in @(Get-Process -Name $Name -ErrorAction SilentlyContinue)) {
        try {if(Test-UnhobbleXSceneProcessActive $process){$active=$true}}finally{$process.Dispose()}
    }
    return $active
}
# The GUID of virtual desktop n (1 = the first in Task View): Explorer keeps their IDs in order, 16 bytes each, in VirtualDesktopIDs.
function Get-UnhobbleXVirtualDesktopId([int]$Number) {
    $ids=(Get-ItemProperty -LiteralPath 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Explorer\VirtualDesktops' -ErrorAction SilentlyContinue).VirtualDesktopIDs
    $count=if($ids){[int]($ids.Length/16)}else{0}
    if($Number -lt 1 -or $Number -gt $count){throw "Virtual desktop $Number does not exist: this PC has $(if($count){$count}else{'only one (or none listed)'}). Add one in Task View (Win+Tab)."}
    $bytes=New-Object byte[] 16; [Array]::Copy($ids,($Number-1)*16,$bytes,0,16)
    return ([Guid]::new($bytes)).ToString('B')
}
function Get-UnhobbleXSceneDisplay {
    param([ValidateSet('window1080','window720','fullscreen')][string]$Mode='window1080', [int]$Width=0, [int]$Height=0, [switch]$BackgroundLaunch,
          [ValidateRange(0,32)][int]$VirtualDesktop=0)   # 1..n: open the game on that virtual desktop (Task View's order); 0: the current one
    $windowed=$Mode -ne 'fullscreen'
    if($Mode -eq 'fullscreen') {
        if(-not ('UnhobbleXDisplayDpi' -as [type])) {
            Add-Type 'using System.Runtime.InteropServices; public static class UnhobbleXDisplayDpi { [DllImport("user32.dll")] public static extern bool SetProcessDPIAware(); }'
        }
        [void][UnhobbleXDisplayDpi]::SetProcessDPIAware()
        Add-Type -AssemblyName System.Windows.Forms
        $bounds=[Windows.Forms.Screen]::PrimaryScreen.Bounds
        $Width=$bounds.Width; $Height=$bounds.Height
    } else {
        if($Width -le 0){$Width=if($Mode -eq 'window720'){1280}else{1920}}
        if($Height -le 0){$Height=if($Mode -eq 'window720'){720}else{1080}}
    }
    $desktopId=$null
    if($VirtualDesktop -gt 0) {
        if(!$windowed){throw 'A virtual desktop can be chosen only for a windowed scene.'}
        $desktopId=Get-UnhobbleXVirtualDesktopId $VirtualDesktop
    }
    [pscustomobject]@{Mode=$Mode;Width=$Width;Height=$Height;Windowed=$windowed;FreeMouse=$windowed;BackgroundLaunch=($windowed -and ([bool]$BackgroundLaunch -or [bool]$desktopId));VirtualDesktop=$VirtualDesktop;VirtualDesktopId=$desktopId;Label=("{0}x{1} {2}" -f $Width,$Height,$(if($windowed){'windowed, free mouse'}else{'fullscreen'}))+$(if($desktopId){", on virtual desktop $VirtualDesktop"}else{''})}
}
# Fullscreen scenes run at each game's highest graphics settings, anti-aliasing included, so their numbers are comparable and the effects show at their best.
# Each scene script backs up the player's settings files before it changes them and restores them afterwards.  The values are the top choices of the
# games' own options: Arkham's launcher (BmGame\Config\Launcher.ini [DetailSettings_VeryHigh]; anti-aliasing 12 = "16xQ" in Localization\INT\PC.int),
# Borderlands 2's and Mirror's Edge's options menus, the Metro benchmark tools (Metro_TestScene.ps1) and the Cryostasis demo's launcher
# (TechDemoLauncher.exe: texture/normal/reflection maps 0 = best, real shadows on, anisotropy 4 x 4).  Mafia II keeps its options in its
# bit-packed profile; Set-UnhobbleXMafia2MaxGraphics below writes them there.
function Get-UnhobbleXMaxGraphics([string]$Game) {
    $on=@('DynamicLights','DynamicShadows','LightEnvironmentShadows','DepthOfField','Bloom','Distortion','LensFlares','StaticDecals','DynamicDecals','UnbatchedDecals')
    $system=[ordered]@{}; foreach($key in $on){$system[$key]='True'}
    switch($Game) {
        'Arkham' {
            foreach($key in @('MotionBlur','FogVolumes','AmbientOcclusion')){$system[$key]='True'}
            $system['DisableSphericalHarmonicLights']='False'; $system['DetailMode']='2'; $system['MaxMultisamples']='12'; $system['MaxAnisotropy']='16'
            return [ordered]@{'SystemSettings'=$system;'Engine.Engine'=[ordered]@{PhysXLevel='2'}}
        }
        'BL2' {
            foreach($key in @('AmbientOcclusion','bAllowLightShafts','FilteredDistortion','FXAA')){$system[$key]='True'}
            $system['DetailMode']='2'; $system['MaxAnisotropy']='16'; $system['PhysXLevel']='2'
            return [ordered]@{'SystemSettings'=$system}
        }
        'ME' {
            foreach($key in @('MotionBlur','DirectionalLightmaps','PhysXEnhanced')){$system[$key]='True'}
            $system['DetailMode']='2'; $system['MaxAnisotropy']='16'; $system['MaxMultisamples']='8'
            return [ordered]@{'SystemSettings'=$system}
        }
        'Alice' {                                                    # AliceEngine.ini; anti-aliasing (MaxMultisamples) stays as the player set it
            foreach($key in @('MotionBlur','AmbientOcclusion','FogVolumes','DirectionalLightmaps','FilteredDistortion','UseHighQualityBloom')){$system[$key]='True'}
            $system['DetailMode']='2'; $system['MaxAnisotropy']='16'
            return [ordered]@{'SystemSettings'=$system;'Engine.Engine'=[ordered]@{PhysXLevel='2'}}
        }
        'Cryo' { return [ordered]@{'@r.diffusemap'='0';'@r.normalmap'='0';'@r.specularmap'='0';'@r.realshadows'='1';'@r.motionblur'='1';'@r.cameramotionblur'='1';'@r.caustic'='1';'@r.anisotropic'='16'} }
    }
    throw "No highest graphics settings are defined for $Game."
}
# Sets Key=Value lines in INI text, section by section (an existing key is replaced in place, a missing one added at the end of its section, a missing section
# appended).  The line endings are kept.
function Set-UnhobbleXIniText([string]$Text,$Sections) {
    $newLine=if($Text.Contains("`r`n")){"`r`n"}else{"`n"}
    $lines=[Collections.Generic.List[string]]::new([string[]]($Text -split '\r?\n'))
    foreach($section in $Sections.Keys) {
        $start=-1
        for($i=0;$i -lt $lines.Count;$i++){if($lines[$i].Trim() -ieq "[$section]"){$start=$i;break}}
        if($start -lt 0){
            while($lines.Count -gt 0 -and $lines[$lines.Count-1] -eq ''){$lines.RemoveAt($lines.Count-1)}
            $lines.Add('');$lines.Add("[$section]");$start=$lines.Count-1;$lines.Add('')
        }
        foreach($key in $Sections[$section].Keys) {
            $end=$lines.Count
            for($i=$start+1;$i -lt $lines.Count;$i++){if($lines[$i].StartsWith('[')){$end=$i;break}}
            $line="$key=$($Sections[$section][$key])"; $found=$false
            for($i=$start+1;$i -lt $end;$i++){if($lines[$i] -match ('^\s*'+[regex]::Escape($key)+'\s*=')){$lines[$i]=$line;$found=$true}}
            if(-not $found){$at=$end;while($at -gt $start+1 -and $lines[$at-1].Trim() -eq ''){$at--};$lines.Insert($at,$line)}
        }
    }
    return [string]::Join($newLine,$lines)
}
# The same for a file, keeping its encoding (a byte-order mark if it had one; the system code page otherwise, as the UE3 games write them).
function Set-UnhobbleXIniFile([string]$Path,$Sections) {
    $bytes=[IO.File]::ReadAllBytes($Path); $encoding=[Text.Encoding]::Default; $skip=0
    if($bytes.Length -ge 3 -and $bytes[0] -eq 0xEF -and $bytes[1] -eq 0xBB -and $bytes[2] -eq 0xBF){$encoding=[Text.UTF8Encoding]::new($true);$skip=3}
    elseif($bytes.Length -ge 2 -and $bytes[0] -eq 0xFF -and $bytes[1] -eq 0xFE){$encoding=[Text.UnicodeEncoding]::new($false,$true);$skip=2}
    $text=Set-UnhobbleXIniText ($encoding.GetString($bytes,$skip,$bytes.Length-$skip)) $Sections
    [IO.File]::WriteAllBytes($Path,[byte[]]($encoding.GetPreamble()+$encoding.GetBytes($text)))
}
# Mafia II (Classic) keeps its options in Saves\<id>\profile.dat: a header ('PRFL', version 0x16, 'EOHD', -1) and then, from bit 640, the
# value of every node of the game-params tree in schema order.  The bits run least significant first; an int takes as many bits as its range
# needs (value - min), a bool one bit, a float 32, an int64 64 and a string its bytes up to the 0.  The tree (names, types, ranges) is
# edit\tables\gameparams.bin: per node a 4-bit type, a 32-bit field, the name, then per type the range and default; folders end with type 8.
# The values below are the options menu's highest: GlobalSettings 4 = Custom (0-3 are the presets), MSAA on (the game clamps it to 1),
# anisotropic 16x, shadows and geometry High (2), ambient occlusion on, APEX PhysX High (2).  The edit is in place; nothing changes length, and the hash
# at the end of the file is renewed.
$UnhobbleXMafia2ProfileSource=@'
using System;
using System.Collections.Generic;
using System.IO;
using System.Text;
public static class UnhobbleXMafia2Profile {
    class Bits {
        public byte[] Data; public long Pos;
        public Bits(byte[] data, long pos) { Data = data; Pos = pos; }
        public ulong Read(int n) {
            if (Pos + n > (long)Data.Length * 8) throw new InvalidDataException("Read past the end of the file.");
            ulong v = 0;
            for (int i = 0; i < n; i++, Pos++) if (((Data[Pos >> 3] >> (int)(Pos & 7)) & 1) != 0) v |= 1UL << i;
            return v;
        }
        public string Str() {
            StringBuilder s = new StringBuilder();
            for (;;) { int c = (int)Read(8); if (c == 0) return s.ToString(); if (s.Length > 4096) throw new InvalidDataException("Unterminated string."); s.Append((char)c); }
        }
        public void Write(long pos, int n, ulong v) {
            for (int i = 0; i < n; i++, pos++) {
                int mask = 1 << (int)(pos & 7);
                if (((v >> i) & 1) != 0) Data[pos >> 3] |= (byte)mask; else Data[pos >> 3] &= (byte)~mask;
            }
        }
    }
    class Node { public int Type; public string Path; public int Min; public int Bits; public List<Node> Kids = new List<Node>(); }
    static int BitsFor(uint range) { int i = 1; while (i < 32 && ((1u << i) - 1) < range) i++; return i; }
    static Node Schema(Bits b, string parent) {
        int t = (int)b.Read(4);
        if (t == 8) return null;
        Node n = new Node(); n.Type = t; b.Read(32); string name = b.Str(); n.Path = parent.Length > 0 ? parent + "." + name : name;
        switch (t) {
            case 5: case 6: for (;;) { Node k = Schema(b, n.Path); if (k == null) break; n.Kids.Add(k); } break;
            case 0: b.Read(1); break;
            case 1: case 4: n.Min = (int)(uint)b.Read(32); int max = (int)(uint)b.Read(32); n.Bits = BitsFor((uint)(max - n.Min)); b.Read(n.Bits); break;
            case 2: { b.Read(32); b.Read(32); b.Read(32); uint step = (uint)b.Read(32); if (step != 0 && step != 0x80000000u) throw new InvalidDataException("Stepped float " + n.Path + " is not supported."); break; }
            case 3: b.Read(32); b.Str(); break;
            case 7: b.Read(64); b.Read(64); b.Read(64); break;
            default: throw new InvalidDataException("Unknown game-params node type " + t + ".");
        }
        return n;
    }
    class Value { public long Pos; public int Bits; public int Min; public long Number; public string Text; }
    static void Values(Bits b, Node n, Dictionary<string, Value> into) {
        if (n.Type == 5 || n.Type == 6) { foreach (Node k in n.Kids) Values(b, k, into); return; }
        Value v = new Value(); v.Pos = b.Pos; v.Min = n.Min;
        switch (n.Type) {
            case 0: v.Bits = 1; v.Number = (long)b.Read(1); break;
            case 1: case 4: v.Bits = n.Bits; v.Number = n.Min + (long)b.Read(n.Bits); break;
            case 2: v.Bits = 32; b.Read(32); break;
            case 3: v.Text = b.Str(); break;
            case 7: v.Bits = 64; b.Read(64); break;
        }
        into[n.Path] = v;
    }
    static readonly string[] Names = { "GlobalSettings", "MSAA", "AnisotropicFiltering", "ShadowQuality", "AmbientOcclusion", "GeometryDetail", "ApexPhysx" };
    static readonly int[] Highest = { 4, 1, 16, 2, 1, 2, 2 };
    static readonly int[] Ceiling = { 4, 4, 16, 2, 1, 2, 2 };
    // The verified Public Demo expects "Default" where Classic writes a
    // 17-digit profile name. Adapt only a backed-up profile for this run.
    public static bool PrepareDemo(string profile, string gameParams) {
        byte[] data = File.ReadAllBytes(profile);
        if (data.Length < 100 || Encoding.ASCII.GetString(data,0,4)!="PRFL" ||
            BitConverter.ToInt32(data,4)!=0x16 || Encoding.ASCII.GetString(data,72,4)!="EOHD" ||
            BitConverter.ToInt32(data,76)!=-1 || !Signed(data)) return false;
        string name = Encoding.ASCII.GetString(data,16,32).TrimEnd('\0');
        if (name.Length!=17 || name.Trim("0123456789".ToCharArray()).Length!=0) return false;
        Bits schema = new Bits(File.ReadAllBytes(gameParams),0);
        Node root = Schema(schema,"");
        if (root == null || root.Path != "gameparams" || schema.Pos + 8 < 8L*schema.Data.Length) return false;
        Dictionary<string,Value> fields = new Dictionary<string,Value>();
        Values(new Bits(data,640),root,fields);
        Value field;
        if (!fields.TryGetValue("gameparams.ProfileName",out field) || field.Pos!=671 || field.Text!=name) return false;

        // Both names are null terminated. The packed name starts one bit
        // before a byte boundary, so preserve the adjacent bits on both ends.
        const string target = "Default";
        int removed = name.Length-target.Length;
        byte[] copy = new byte[data.Length-removed];
        Array.Copy(data,copy,copy.Length);
        // Header identifier written by the demo for its Default profile.
        BitConverter.GetBytes(0x9CB5C00Fu).CopyTo(copy,12);
        Array.Clear(copy,16,32);
        Encoding.ASCII.GetBytes(target).CopyTo(copy,16);
        Bits packed = new Bits(copy,0);
        for(int i=0;i<target.Length;i++) packed.Write(field.Pos+8*i,8,target[i]);
        long end = field.Pos+8*target.Length;
        Bits rest = new Bits(data,end+8*removed);
        for(long pos=end;pos<8L*(copy.Length-8);pos++) packed.Write(pos,1,rest.Read(1));
        BitConverter.GetBytes(Hash(copy)).CopyTo(copy,copy.Length-8);
        BitConverter.GetBytes(4).CopyTo(copy,copy.Length-4);
        Dictionary<string,Value> check = new Dictionary<string,Value>();
        Values(new Bits(copy,640),root,check);
        foreach (var pair in fields) {
            Value after = check[pair.Key];
            if (after.Number != pair.Value.Number ||
                after.Text != (pair.Key == "gameparams.ProfileName" ? target : pair.Value.Text)) return false;
        }
        File.WriteAllBytes(profile,copy);
        return true;
    }

    // Returns "Name old->new, ..." and writes the file only when something changes.  Anything unexpected throws before writing.
    public static string SetHighest(string profile, string gameParams) {
        byte[] schemaBytes = File.ReadAllBytes(gameParams);
        Bits sb = new Bits(schemaBytes, 0); Node root = Schema(sb, "");
        if (root == null || root.Path != "gameparams" || sb.Pos + 8 < (long)schemaBytes.Length * 8) throw new InvalidDataException("gameparams.bin was not recognised.");
        byte[] data = File.ReadAllBytes(profile);
        if (data.Length < 0x60 || Encoding.ASCII.GetString(data, 0, 4) != "PRFL" || BitConverter.ToInt32(data, 4) != 0x16 || Encoding.ASCII.GetString(data, 0x48, 4) != "EOHD" || BitConverter.ToInt32(data, 0x4C) != -1)
            throw new InvalidDataException("profile.dat header was not recognised.");
        Bits pb = new Bits(data, 640); Dictionary<string, Value> values = new Dictionary<string, Value>(); Values(pb, root, values);
        string headerName = Encoding.ASCII.GetString(data, 0x10, 32).TrimEnd('\0');
        Value pn;
        if (!values.TryGetValue("gameparams.ProfileName", out pn) || pn.Text != headerName) throw new InvalidDataException("profile.dat does not match gameparams.bin.");
        bool signed = Signed(data);
        StringBuilder report = new StringBuilder(); bool changed = false;
        for (int i = 0; i < Names.Length; i++) {
            Value v;
            if (!values.TryGetValue("gameparams.Options.VideoSettings." + Names[i], out v) || v.Bits == 0) throw new InvalidDataException("Option " + Names[i] + " is missing.");
            if (v.Number < 0 || v.Number > Ceiling[i]) throw new InvalidDataException("Option " + Names[i] + " has an unexpected value " + v.Number + ".");
            if (report.Length > 0) report.Append(", ");
            report.Append(Names[i]).Append(' ').Append(v.Number).Append("->").Append(Highest[i]);
            if (v.Number != Highest[i]) { pb.Write(v.Pos, v.Bits, (ulong)(uint)(Highest[i] - v.Min)); changed = true; }
        }
        if (changed && signed) BitConverter.GetBytes(Hash(data)).CopyTo(data, data.Length - 8);
        if (changed) File.WriteAllBytes(profile, data);
        return report.ToString();
    }
    // The file ends with a 4-byte hash of everything before it, then the hash's length (4).  The game reports the save as damaged and waits
    // for the player to accept when the hash does not match, so an edit has to renew it.  The hash is h = h * 33 + byte from 5381, bytes signed.
    static uint Hash(byte[] data) {
        uint h = 5381;
        for (int i = 0; i < data.Length - 8; i++) h = unchecked(h * 33 + (uint)(int)(sbyte)data[i]);
        return h;
    }
    static bool Signed(byte[] data) {
        return BitConverter.ToInt32(data, data.Length - 4) == 4 && BitConverter.ToUInt32(data, data.Length - 8) == Hash(data);
    }
}
'@
# Sets the highest video options in every profile under Mafia II's Saves folder; returns one line per profile.
function Set-UnhobbleXMafia2MaxGraphics([string]$Saves,[string]$GameParams) {
    if(-not ('UnhobbleXMafia2Profile' -as [type])){Add-Type -TypeDefinition $UnhobbleXMafia2ProfileSource}
    $profiles=@(Get-ChildItem -LiteralPath $Saves -Filter 'profile.dat' -File -Recurse -ErrorAction SilentlyContinue)
    if(-not $profiles.Count){throw 'No Mafia II profile was found; start the game once to create one.'}
    foreach($profile in $profiles){"$($profile.Directory.Name): "+[UnhobbleXMafia2Profile]::SetHighest($profile.FullName,$GameParams)}
}
function Get-UnhobbleXDisplayHash([string]$Path) {
    $sha=[Security.Cryptography.SHA256]::Create();$stream=[IO.File]::OpenRead($Path)
    try{return [BitConverter]::ToString($sha.ComputeHash($stream))}finally{$stream.Dispose();$sha.Dispose()}
}
# The files a scene run changes beside the game's loader, and puts back afterwards.
$UnhobbleXDisplayRunFiles=@('PhysXLoader.dll','par_window.txt','par_bgactive.txt','par_freemouse.txt','par_frontlaunch.txt','par_desktop.txt')
# Marks the run for the panel: a game it finds this file beside is a test scene or benchmark, so the panel does not save that game's mode and threads
# as the player's startup default (MainForm.sceneSession). Never backed up: restoring always deletes it, so one left by a crashed run goes with the next.
$UnhobbleXSceneRunMarker='unhobblex_scene_run.txt'
function Start-UnhobbleXDisplayRun([string]$GameDirectory,[string]$Loader,$Display,[string]$BackupRoot) {
    $installedLoader=Join-Path $GameDirectory 'PhysXLoader.dll'
    $keepLoader=[IO.File]::Exists($installedLoader) -and [IO.File]::Exists($Loader) -and
        (Get-UnhobbleXDisplayHash $installedLoader) -eq (Get-UnhobbleXDisplayHash $Loader)
    # Check before creating a recovery run or changing any file. An exited game
    # can still have its DLL held by crash reporting or another process.
    foreach($name in $UnhobbleXDisplayRunFiles) {
        if($name -eq 'PhysXLoader.dll' -and $keepLoader){continue}
        $path=Join-Path $GameDirectory $name
        if([IO.File]::Exists($path)) {
            try {$probe=[IO.File]::Open($path,[IO.FileMode]::Open,[IO.FileAccess]::ReadWrite,[IO.FileShare]::None);$probe.Dispose()}
            catch {throw "Cannot prepare this scene because '$name' is locked or inaccessible. A file lock can remain after the game has exited. Close any crash dialog; if the game is already closed and the lock persists, restart Windows. No display-launch files have been changed. Details: $($_.Exception.Message)"}
        }
    }
    if(!$BackupRoot){$BackupRoot=Join-Path $(if($env:UNHOBBLEX_DATA){$env:UNHOBBLEX_DATA}else{Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) 'UnhobbleX'}) 'display-runs'}
    $run=Join-Path $BackupRoot ([Guid]::NewGuid().ToString('N'))
    [void][IO.Directory]::CreateDirectory($run)
    $entries=@();$i=0
    foreach($name in $UnhobbleXDisplayRunFiles) {
        $path=Join-Path $GameDirectory $name;$exists=[IO.File]::Exists($path);$backup=Join-Path $run ([string]$i+'.bin');$i++
        if($exists){[IO.File]::Copy($path,$backup)}
        $entries+=@{name=$name;existed=$exists;backup=$backup;hash=$(if($exists){Get-UnhobbleXDisplayHash $backup}else{$null})}
    }
    $state=@{game=[IO.Path]::GetFullPath($GameDirectory);run=$run;files=$entries}
    $state|ConvertTo-Json -Depth 5|Set-Content -LiteralPath (Join-Path $run 'manifest.json') -Encoding UTF8
    Write-Host "Display backup: $run (recovery: FixPhysx_SceneLauncher.ps1 -RestoreDisplayRun '$run')"
    try {
        if(!$keepLoader){[IO.File]::Copy($Loader,$installedLoader,$true)}
        [IO.File]::WriteAllText((Join-Path $GameDirectory $UnhobbleXSceneRunMarker),"A test scene or benchmark is running. UnhobbleX removes this file when the game closes.`r`n")
        foreach($name in @('par_window.txt','par_bgactive.txt','par_freemouse.txt','par_frontlaunch.txt')) {
            $path=Join-Path $GameDirectory $name
            if($Display.Windowed -and ($name -ne 'par_frontlaunch.txt' -or !$Display.BackgroundLaunch)){[IO.File]::WriteAllText($path,$(if($name -eq 'par_window.txt'){'20 20'}else{''}))}
            elseif([IO.File]::Exists($path)){[IO.File]::Delete($path)}
        }
        $desktopFile=Join-Path $GameDirectory 'par_desktop.txt'     # the loader moves the game window there (loader/par_bg.c)
        if($Display.PSObject.Properties['VirtualDesktopId'] -and $Display.VirtualDesktopId){[IO.File]::WriteAllText($desktopFile,$Display.VirtualDesktopId)}
        elseif([IO.File]::Exists($desktopFile)){[IO.File]::Delete($desktopFile)}
    } catch {
        $preparationError=$_
        try {Restore-UnhobbleXDisplayRun $state}
        catch {Write-Warning "Display preparation failed and cleanup could not finish. Recovery backup: $run. Cleanup error: $($_.Exception.Message)"}
        throw $preparationError
    }
    return $state
}
function Restore-UnhobbleXDisplayRun($State) {
    foreach($entry in $State.files) {
        if($entry.name -notin @('PhysXLoader.dll','par_window.txt','par_bgactive.txt','par_freemouse.txt','par_frontlaunch.txt','par_desktop.txt')){throw 'Invalid display backup entry.'}
        $path=Join-Path $State.game $entry.name
        $backup=[IO.Path]::GetFullPath($entry.backup)
        if(!$backup.StartsWith([IO.Path]::GetFullPath($State.run).TrimEnd('\')+'\',[StringComparison]::OrdinalIgnoreCase)){throw 'Display backup is outside its run directory.'}
        if($entry.existed -and (Get-UnhobbleXDisplayHash $backup) -ne $entry.hash){throw 'Display backup hash mismatch.'}
        # A failed copy may have left the original DLL intact but still loaded.
        # Don't overwrite an already restored file merely to confirm cleanup.
        if($entry.existed -and [IO.File]::Exists($path) -and (Get-UnhobbleXDisplayHash $path) -eq $entry.hash){continue}
        for($attempt=0;;$attempt++) {
            try {
                if($entry.existed){[IO.File]::Copy($entry.backup,$path,$true)}elseif([IO.File]::Exists($path)){[IO.File]::Delete($path)}
                break
            } catch {if($attempt -ge 9){throw};Start-Sleep -Milliseconds 300}
        }
        if($entry.existed -and (Get-UnhobbleXDisplayHash $path) -ne $entry.hash){throw 'Display restoration hash mismatch.'}
    }
    $marker=Join-Path $State.game 'unhobblex_scene_run.txt'
    for($attempt=0;[IO.File]::Exists($marker);$attempt++) {
        try {[IO.File]::Delete($marker)} catch {if($attempt -ge 9){throw};Start-Sleep -Milliseconds 300}
    }
    [IO.File]::WriteAllText((Join-Path $State.run 'restored.txt'),'complete')
}
