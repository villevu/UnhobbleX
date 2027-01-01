using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Diagnostics;
using System.Drawing;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Security.Cryptography;
using System.Text;
using System.Threading;
using System.Web.Script.Serialization;
using System.Windows.Forms;

namespace UnhobbleX
{
    sealed class BenchmarkChoice
    {
        public TestScene Scene;
        public string GameName; public int AppId;
        public SceneTake Take;
        const string DistilleryTargetsResource="Take.mafia2_distillery_targets.json";
        // Every scene records the same window of the game's own clock (a warm-up, then the window), so runs cover the same stretch.
        public static int StandardWarmup=15, StandardWindow=60, MinimumWindow=5;      // (settable so tests can use a short window)
        public const int LoadAllowance=90;
        // The Mirror's Edge flyby runs 90 s (its full-length copy, tools/me_flyby_full.ps1); its fade to white starts at 87 s, about 92 s after the
        // first timed frame (2026-12-17 run), so the window ends a few seconds before it.
        public const int FlybyWarmup=15, FlybyWindow=70;
        // A recorded take opens with a few seconds before the PhysX stage does any work (Borderlands 2's Fridge: the first steps come at 3.3-3.9 s of
        // the replay in every mode, and the game renders 240-290 FPS until then). Those seconds are left out; the replay window is on the
        // game's clock, so the same moment is cut in every mode.
        public const double TakeLeadInSeconds=4.0;
        // The scene launcher's safety limit: loading, then the warm-up and window, and never less than the scene's own minimum.
        public int LimitFor(int warmup,int window) { return Math.Max(Scene.MinimumSeconds,LoadAllowance+warmup+window); }
        // With automatic detection the benchmark's length is not known up front, and a scene that waits on a results screen only closes at
        // this limit. Scenes with a minimum run time use it (plus the warm-up); the others end by themselves or use the longest-benchmark setting.
        public int AutoLimitFor(int warmup,int longest) { return Scene.MinimumSeconds>0?Scene.MinimumSeconds+warmup:LimitFor(warmup,longest); }
        bool DistilleryTargets { get { return Take!=null && Take.Resource==DistilleryTargetsResource; } }
        public string Name { get { return DistilleryTargets?Take.Title:Scene.Name; } }
        public string ResultSceneId { get { return DistilleryTargets?"distillery-street-targets":Scene.Id; } }
        public int ReplayScoreRev { get { return DistilleryTargets?3:Take.Kind=="mafia-street-take" || Take.Kind=="metro-fire-take"?1:4; } }
        // The launcher's log line that carries the replay window (first frame, last frame, frame count on the game's clock) for this kind of take.
        public string ReplayMarker { get { return Take.Kind=="mafia-street-take"?"mafia-replay-window":Take.Kind=="metro-fire-take"?"metro-replay-window":"bl2-replay-window"; } }
        public string TakeDescription
        {
            get
            {
                if(Take.Kind=="metro-fire-take")
                    return "Loads the Revolution level, continues past the chapter screen and waits out the intro, then fires six revolver cylinders (36 shots) into the wall in front, reloading between them. The hits throw PhysX debris that piles up on the floor; the view then tilts down to the rubble and holds there for 10 seconds. Frame timing covers the "+Take.Measured.ToString("0")+" s from the first shot.";
                if(Take.Kind!="mafia-street-take")
                    return "The game replays the recorded movement and shots with a Torgue Spitter (Torgue explosive assault rifle, minigun barrel) as its second gun. Frame timing covers the replay after its first "+TakeLeadInSeconds.ToString("0.#")+" s, before the PhysX stage starts working.";
                string action=DistilleryTargets
                    ?"Fires at three cars until they explode, sweeps across the wooden crate stack at two heights, then spends about 10 seconds on the factory windows."
                    :"Replays aimed Thompson bursts from the curb outside the distillery.";
                return action+" Frame timing covers the take. In windowed mode, set APEX PhysX to Medium or High to exercise cloth and debris.";
            }
        }
        public bool Flyby { get { return Scene.Kind=="MEFlyby"; } }
        public bool Manual { get { return Scene.Game=="ME" && !Flyby; } }
        public override string ToString() { return GameName+" — "+Name+(Take!=null?" (recorded take)":Manual?" (manual)":""); }
        public static BenchmarkChoice[] Catalog()
        {
            var scenes=SceneLauncher.Catalog();
            string[] games={"Arkham","ArkhamCity","BL2","BL2","Cryo","Mafia2","Mafia2Demo","ME","ME","Metro2033","MetroLL"};
            string[] ids={"benchmark","benchmark","benchmark","stress","techdemo","benchmark","benchmark","benchmark","pirandello-e","benchmark","benchmark"};
            string[] names={"Batman: Arkham Asylum","Batman: Arkham City","Borderlands 2","Borderlands 2","Cryostasis Tech Demo","Mafia II Classic","Mafia II Public Demo","Mirror's Edge","Mirror's Edge","Metro 2033","Metro: Last Light"};
            int[] apps={35140,200260,49520,49520,0,50130,50280,17410,17410,43110,43160};
            var choices=new List<BenchmarkChoice>();
            for(int i=0;i<games.Length;i++)choices.Add(new BenchmarkChoice { Scene=scenes.Single(s=>s.Game==games[i] && s.Id==ids[i]),GameName=names[i],AppId=apps[i] });
            var fridge=scenes.Single(s=>s.Game=="BL2" && s.Id=="fridge");
            var takes=SceneLauncher.Takes();
            var take=takes.FirstOrDefault(t=>t.Resource=="Take.bl2_fridge.json" && t.Kind=="bl2-demo-take" &&
                string.Equals(t.Map,fridge.Route,StringComparison.OrdinalIgnoreCase) && t.Duration>0 && string.IsNullOrEmpty(t.ModeSchedule));
            if(take!=null)choices.Insert(choices.FindLastIndex(c=>c.Scene.Game=="BL2")+1,
                new BenchmarkChoice { Scene=fridge,GameName="Borderlands 2",AppId=49520,Take=take });
            var street=scenes.Single(s=>s.Game=="Mafia2Demo" && s.Id=="distillery-street");
            foreach(string resource in new[]{"Take.mafia2_distillery.json",DistilleryTargetsResource})
            {
                take=takes.FirstOrDefault(t=>t.Resource==resource && t.Kind=="mafia-street-take" &&
                    t.Map==street.Route && t.Duration>=2 && t.Duration<=90 && !string.IsNullOrWhiteSpace(t.Title));
                if(take!=null)choices.Insert(choices.FindLastIndex(c=>c.Scene.Game=="Mafia2Demo")+1,
                    new BenchmarkChoice { Scene=street,GameName="Mafia II Public Demo",AppId=50280,Take=take });
            }
            var revolution=scenes.SingleOrDefault(s=>s.Game=="MetroLL" && s.Id=="revolution");
            take=revolution==null?null:takes.FirstOrDefault(t=>t.Resource=="Take.metroll_revolution_wall.json" && t.Kind=="metro-fire-take" &&
                t.Map==revolution.Route && t.Duration>=2 && t.Duration<=120 && !string.IsNullOrWhiteSpace(t.Title));
            if(take!=null)choices.Insert(choices.FindLastIndex(c=>c.Scene.Game=="MetroLL")+1,
                new BenchmarkChoice { Scene=revolution,GameName="Metro: Last Light",AppId=43160,Take=take });
            return choices.ToArray();
        }
    }
    struct BenchmarkFrame { public uint Time; public float Ms; public int Mode, Threads, Attach; public int? EffectsStatus; }
    sealed class BenchmarkRun
    {
        public int Schema=1;
        public string Id, StartedUtc, Game, SceneId, Scene, Directory, Status, Note, PanelVersion, LoaderHash, Modes, ThreadCounts, Source;
        // A series is one run per mode, recorded back to back (the comparison clips); RequestedMode is off, exact, enhanced or gpu.
        public string SeriesId, RequestedMode, DisplayMode, MetroSsaa;
        // UnhobbleX+ / Max effort the run was locked to (ParCtl.budget_bench), e.g. "fixed 70% cloth effort"; null for other modes or a run from before it existed.
        public string Budget, FrameRateRequest, FrameRateApplied, VSync;
        // The game's own benchmark score, when its scene reports one (Arkham City: "min=.. avg=.. max=.." from benchmark.log), else null.
        public string GameScore;
        // What the game's PhysX SDK got (ParCtl.physx_processor): "CPU", "GPU", or null when the loader did not say (one from before it could); GpuName: the card the NVIDIA setting named.
        public string PhysXProcessor, GpuName;
        public bool Manual, StoppedEarly, Video, BackgroundLaunch;
        // Auto detection: the span of sustained PhysX stage activity (UTC wall-clock ms), when it was found; Detected is false when the fixed window was used.
        public bool AutoDetect, Detected;
        // Revisions are scoped to a scene. Distillery targets 2 adds the glass sweeps, and 3 expands the crate sequence. Fridge 4 uses the Torgue Spitter.
        public int ScoreRev;
        public double BenchStartUnixMs, BenchEndUnixMs;
        public int LauncherExitCode, Frames, InvalidFrames, LostFrames, Restarts, WarmupSeconds, SegmentSeconds, MaximumSceneSeconds, LogicalProcessors, SeriesIndex, SeriesCount, ClockSamples;
        // PhysX steps the hook timed (physics.csv, warm-up included), and steps the ring had already overwritten when it was read.
        public int PhysicsSteps, LostPhysicsSteps;
        // UTC wall-clock ms at game_clock_ms 0 (of the last connection), so frames.csv lines up with the video's timestamps.
        public double Seconds, ElapsedSeconds, AverageFps, Low1Fps, WorstMs, ClockZeroUnixMs;
        public float[] Chart=new float[0];
        // frames.csv's requested mode: 0 Original PhysX, 1 UnhobbleX, 2 UnhobbleX+, 3 UnhobbleX Max, 4 NVIDIA GPU PhysX
        public const int GpuMode=4;
        public static string ModeName(int m){return m==0?"Original PhysX":m==1?"UnhobbleX":m==2?"UnhobbleX+":m==GpuMode?"NVIDIA GPU PhysX":"UnhobbleX Max";}
        public string SsaaSummary() {
            if(MetroSsaa!="Default")return MetroSsaa;
            return DisplayMode=="fullscreen"?"Default (4x)":"Default (saved setting)";
        }
        // The run's processor against its request: null when they agree (or the loader did not say), else what went wrong.
        public string ProcessorMismatch()
        {
            if(PhysXProcessor==null || RequestedMode==null)return null;
            bool wantGpu=RequestedMode=="gpu";
            if(wantGpu && PhysXProcessor!="GPU")return "NVIDIA GPU PhysX was requested, but the game's PhysX ran on the CPU. Check the PhysX processor in NVIDIA Control Panel, and the game's own PhysX option.";
            if(!wantGpu && PhysXProcessor=="GPU")return "A CPU mode was planned, but the game's PhysX ran on the GPU (NVIDIA Control Panel setting), where UnhobbleX has no effect. Set the PhysX processor to CPU to benchmark UnhobbleX.";
            return null;
        }
        // Label / value rows for the Info view; settings that were not used or not recorded are left out.
        public List<string[]> InfoRows()
        {
            var rows=new List<string[]>();
            Action<string,string> add=delegate(string label,string value){if(!string.IsNullOrWhiteSpace(value))rows.Add(new[]{label,value});};
            Func<double,string> sec=delegate(double s){return s.ToString("0.0",CultureInfo.CurrentCulture)+" s";};
            add("Game",Game);add("Scene",Scene);add("Recorded (UTC)",StartedUtc);
            add("Status",Status+(StoppedEarly?" (stopped early)":"")+(Manual?" · manual run":""));
            if(RequestedMode!=null)add("Mode planned",ModePlan.Name(RequestedMode));
            if(SeriesId!=null)add("Series",(SeriesIndex+1)+" of "+SeriesCount);
            add("Modes seen",Modes);
            add("Threads",ThreadCounts+(LogicalProcessors>0?" of "+LogicalProcessors+" logical":""));
            add("Budget",Budget);
            add("Frame rate requested",FrameRateRequest);
            add("Frame rate applied",FrameRateApplied);
            add("VSync",VSync);
            add("PhysX on",PhysXProcessor==null?null:PhysXProcessor+(GpuName!=null?" ("+GpuName+")":""));
            add("Display",string.IsNullOrEmpty(DisplayMode)?null:SceneLauncher.DisplayName(DisplayMode)+(BackgroundLaunch?" · behind other windows":""));
            add("SSAA",SsaaSummary());
            add("Scene time",MaximumSceneSeconds>0?"up to "+MaximumSceneSeconds+" s"+(SegmentSeconds>0?" · recorded window "+SegmentSeconds+" s":""):null);
            if(AutoDetect)add("Benchmark span",Detected?"found from PhysX activity: "+((BenchEndUnixMs-BenchStartUnixMs)/1000).ToString("0.0",CultureInfo.CurrentCulture)+" s":"PhysX activity not found; the fixed window was used");
            add("Warm-up",WarmupSeconds+(AutoDetect && Detected?" s after PhysX started":" s"));
            add("Video",Video?"recorded (capture.mkv)":"not recorded");
            add("Captured",sec(Seconds)+(ElapsedSeconds>0?" of "+sec(ElapsedSeconds)+" elapsed":""));
            add("Frames",Frames.ToString("N0")+" · skipped "+LostFrames+" · invalid "+InvalidFrames);
            add("Average",AverageFps>0?AverageFps.ToString("0.0",CultureInfo.CurrentCulture)+" FPS":"—");
            add("1% low",Low1Fps>0?Low1Fps.ToString("0.0",CultureInfo.CurrentCulture)+" FPS":"—");
            add("Worst frame",WorstMs>0?WorstMs.ToString("0.0",CultureInfo.CurrentCulture)+" ms":"—");
            if(PhysicsSteps>0)add("Physics steps",PhysicsSteps.ToString("N0")+(LostPhysicsSteps>0?" · "+LostPhysicsSteps.ToString("N0")+" lost":""));
            add("Game score",GameScore);
            if(Restarts>0)add("Game restarts",Restarts.ToString());
            if(LauncherExitCode!=0)add("Launcher exit",LauncherExitCode.ToString());
            add("Panel",PanelVersion);
            add("Note",Note);
            return rows;
        }
        public void Summarize(List<BenchmarkFrame> data)
        {
            Frames=data.Count;
            if(Frames==0){Modes=ThreadCounts="—";return;}
            double sum=0; var sorted=new double[Frames]; var modes=new SortedSet<int>();var threads=new SortedSet<int>();
            for(int i=0;i<Frames;i++){sorted[i]=data[i].Ms;sum+=data[i].Ms;modes.Add(data[i].Mode);threads.Add(data[i].Threads);}
            Array.Sort(sorted); Seconds=sum/1000;AverageFps=1000*Frames/sum;WorstMs=sorted[Frames-1];
            int n=Math.Max(1,(int)Math.Ceiling(Frames*0.01));double worst=0;for(int i=Frames-n;i<Frames;i++)worst+=sorted[i];Low1Fps=1000*n/worst;
            Modes=string.Join(", ",modes.Select(m=>ModeName(m)));
            ThreadCounts=string.Join(", ",threads.Select(t=>t.ToString(CultureInfo.InvariantCulture)));
            // Buckets are slices of run time (0.5 s each, at most 500), not of the frame count, so a slow and a fast run of the same scene
            // put the same moment at the same place. Each bucket holds its mean frame time, so the chart reads as the average FPS of that slice,
            // the same measure as the Per second view; the 1% low and the Sorted view carry the stutter.
            int buckets=Math.Max(1,Math.Min(500,(int)Math.Ceiling(sum/500)));Chart=new float[buckets];double elapsed=0;var bucketMs=new double[buckets];var bucketFrames=new int[buckets];
            for(int i=0;i<Frames;i++){int bucket=Math.Min(buckets-1,(int)(elapsed*buckets/sum));bucketMs[bucket]+=data[i].Ms;bucketFrames[bucket]++;elapsed+=data[i].Ms;}
            for(int b=0;b<buckets;b++)if(bucketFrames[b]>0)Chart[b]=(float)(bucketMs[b]/bucketFrames[b]);
            for(int b=1;b<buckets;b++)if(Chart[b]==0)Chart[b]=Chart[b-1];          // (a slow frame can span several buckets)
            for(int b=buckets-2;b>=0;b--)if(Chart[b]==0)Chart[b]=Chart[b+1];
        }
    }
    sealed class BenchmarkCapture : IDisposable
    {
        readonly BenchmarkRun run; readonly List<BenchmarkFrame> frames=new List<BenchmarkFrame>(),timeline=new List<BenchmarkFrame>();
        Block block; uint last; bool haveLast; int connections; double firstFrame=-1; readonly Stopwatch clock=Stopwatch.StartNew();
        bool ownsModeLock;
        uint? firstPresent;
        public bool SegmentComplete { get; private set; }
        // The hooked PhysX stage's calls from the loader's step ring (ParCtl.hist, as the live monitor shows them), with wall-clock times.
        struct PhysicsStep {public double UnixMs; public float Ms; public int Flags;}
        readonly List<PhysicsStep> steps=new List<PhysicsStep>(); uint lastStep; bool haveSteps; double lastStepPoll;
        // Per connection: the smallest (wall clock - newest game clock) seen at a poll. A poll is never earlier than the frame
        // it reads, so the minimum over many polls approaches the clocks' true offset.
        readonly List<double> zeros=new List<double>(); readonly List<int> zeroSamples=new List<int>();
        // Every frame including warm-up, with wall-clock times, for comparison videos (timeline.csv).
        public bool KeepTimeline;
        // Auto detection keeps every frame in memory so the span can be cut once the run is over (timeline.csv is still only written for video runs).
        public bool Auto;
        bool Keep {get{return KeepTimeline||Auto;}}
        bool finished;
        // The span of the run where the hooked PhysX stage was working: bins of one second with at least MinStepsPerBin steps,
        // joined across one quiet bin; of the stretches found (at least MinBins long) the one with the most step time wins, so menus
        // or a few idle steps before or after the benchmark are left out. start is the first step of the stretch, end its last, after
        // light edge bins (a loading screen that already steps the stage) are trimmed.
        const int MinStepsPerBin=5,MinBins=3;
        public static bool Detect(double[] unixMs,float[] ms,out double start,out double end)
        {
            start=end=0;int n=unixMs.Length;if(n<MinStepsPerBin*MinBins)return false;
            double t0=unixMs[0];int bins=(int)((unixMs[n-1]-t0)/1000)+1;
            var count=new int[bins];var work=new double[bins];var first=new double[bins];var lastT=new double[bins];
            for(int i=0;i<n;i++){int b=(int)((unixMs[i]-t0)/1000);if(count[b]==0)first[b]=unixMs[i];count[b]++;work[b]+=ms[i];lastT[b]=unixMs[i];}
            double bestWork=0;int b0=-1,b1=-1;
            for(int b=0;b<bins;){
                if(count[b]<MinStepsPerBin){b++;continue;}
                int e=b,quiet=0;double sum=work[b];
                for(int k=b+1;k<bins;k++){
                    if(count[k]>=MinStepsPerBin){e=k;sum+=work[k];quiet=0;}
                    else if(++quiet>1)break;
                }
                if(e-b+1>=MinBins && sum>bestWork){bestWork=sum;b0=b;b1=e;}
                b=e+1;
            }
            if(b0<0)return false;
            // Loading steps the stage lightly before the scene appears (Mafia II: 50-150 steps/s, then 500+): leading and trailing
            // bins with under half the stretch's median step count are left out.
            start=first[b0];end=lastT[b1];
            // Finer pass: 250 ms bins over the stretch, so the edge lands within a quarter second.
            int fine=(int)((end-start)/250)+1;var fc=new int[fine];var ft=new List<double>[fine];
            for(int i=0;i<n;i++)if(unixMs[i]>=start && unixMs[i]<=end){int k=(int)((unixMs[i]-start)/250);fc[k]++;if(ft[k]==null)ft[k]=new List<double>();ft[k].Add(unixMs[i]);}
            var sorted=fc.Where(c=>c>0).OrderBy(c=>c).ToList();
            // The start needs a firmer floor than the end: a slow run (Mafia II without the hook, 12 FPS) steps the stage at only
            // about twice its loading rate, while the end is a sharp cut.
            int median=sorted[sorted.Count/2],floorStart=Math.Max(2,median*7/10),floorEnd=Math.Max(2,median/2);
            int f0=0,f1=fine-1;while(f0<f1 && fc[f0]<floorStart)f0++;while(f1>f0 && fc[f1]<floorEnd)f1--;
            if(ft[f0]==null || ft[f1]==null)return false;
            start=ft[f0][0];end=ft[f1][ft[f1].Count-1];return end>start;
        }
        // Once the run is over: the recorded frames become those inside the detected span, after the warm-up and up to the longest
        // length the user allowed. Without a usable span the fixed window's frames stay (Detected stays false).
        public void Finish()
        {
            if(finished)return;finished=true;
            if(!Auto || steps.Count<MinStepsPerBin*MinBins)return;
            double s,e;if(!Detect(steps.Select(x=>x.UnixMs).ToArray(),steps.Select(x=>x.Ms).ToArray(),out s,out e))return;
            double from=s+run.WarmupSeconds*1000.0,to=Math.Min(e,s+(run.WarmupSeconds+run.SegmentSeconds)*1000.0);
            if(to-from<2000)return;
            var picked=timeline.Where(f=>f.Attach<zeroSamples.Count && zeroSamples[f.Attach]>0 && zeros[f.Attach]+f.Time>=from && zeros[f.Attach]+f.Time<to).ToList();
            if(picked.Count<30)return;
            frames.Clear();frames.AddRange(picked);
            run.Detected=true;run.BenchStartUnixMs=s;run.BenchEndUnixMs=e;SegmentComplete=true;
            run.Note="Frames from "+run.WarmupSeconds+" s after PhysX activity began until it ended ("+((to-from)/1000).ToString("0.0",CultureInfo.InvariantCulture)+" s), found from the hooked PhysX stage's step times."+" Older loaders sample detailed mode and thread count at each poll.";
        }
        public BenchmarkCapture(BenchmarkRun value){run=value;}
        public int Count { get {return frames.Count;} }
        public bool AllFramesEnhanced(){return frames.Count>0 && frames.All(frame=>frame.Mode==(int)PhysMode.Enhanced && frame.EffectsStatus==EffectsStatus.Active);}
        public void RestrictToReplay(uint start,uint end,int expectedFrames)
        {
            frames.RemoveAll(f=>f.Time<=start || f.Time>end);
            steps.RemoveAll(s=>zeros.Count==0 || s.UnixMs<=zeros[zeros.Count-1]+start || s.UnixMs>zeros[zeros.Count-1]+end);
            // The scene records its own frame count between these markers. A match verifies
            // that startup-only counter resets and invalid frames are outside the replay.
            if(expectedFrames>0 && frames.Count==expectedFrames)
                run.Restarts=run.LostFrames=run.InvalidFrames=0;
            else if(expectedFrames>0 && run.LostFrames==0)
                run.LostFrames=Math.Max(1,Math.Abs(expectedFrames-frames.Count));
        }
        public void TrimLeadIn(uint replayStart,double seconds)
        {
            uint from=replayStart+(uint)(seconds*1000);
            frames.RemoveAll(f=>f.Time<=from);
            steps.RemoveAll(st=>zeros.Count==0 || st.UnixMs<=zeros[zeros.Count-1]+from);
        }
        public bool HasVerifiedModeMismatch(PhysMode mode){return frames.Any(frame=>frame.EffectsStatus.HasValue && frame.Mode!=(int)mode);}
        public void Attach(Block next)
        {
            Detach();
            if(connections++>0 && frames.Count>0)run.Restarts++;
            block=next;last=(uint)block.I(Off.FramesTotal);haveLast=true;firstFrame=-1;firstPresent=null;lastStep=(uint)block.I(Off.HistTotal);haveSteps=true;lastStepPoll=WallClock.UnixMs();zeros.Add(double.MaxValue);zeroSamples.Add(0);
        }
        void ClockSample(uint gameMs)
        {
            double now=WallClock.UnixMs();int at=zeros.Count-1;
            if(gameMs==0 || at<0)return;
            zeros[at]=Math.Min(zeros[at],now-gameMs);zeroSamples[at]++;
        }
        public bool Connected { get {return block!=null;} }
        public int Pid {get{return block==null?0:block.Pid;}}
        int previousRate,previousBudget;
        public void RecordRate(BenchmarkRun run,int word)
        {
            if(block.I(Off.RateSchema)==1 && block.I(Off.RateBench)!=word)block.Set(Off.RateBench,word);
            run.FrameRateApplied=RatePicker.Status(block);
            int sync=block.I(Off.RateSchema)==1?block.I(Off.RateSync):0;
            run.VSync=sync==0?"Unknown":sync==1?"Off (DXGI)":sync==10?"D3D9 default":sync==11?"Off (D3D9)":sync==12?"On (D3D9)":"DXGI interval "+(sync-1);
        }
        public void LockMode()
        {
            if (block.I(Off.BenchmarkModeLock) != 0) throw new InvalidOperationException("This game's mode is already locked by a benchmark.");
            block.Set(Off.BenchmarkModeLock, 1);
            previousBudget=block.I(Off.BudgetBench);
            previousRate=block.I(Off.RateBench);
            ownsModeLock = true;
            last = (uint)block.I(Off.FramesTotal);
        }
        // A benchmark's fixed effort (ParCtl.budget_bench): the same physics work on every PC.  Returns what the run got, or null without a block.
        public string LockBudget(int percent,bool bl2)
        {
            if(block==null)return null;
            if(block.I(Off.BudgetSchema)!=1)return "adaptive (this loader has no fixed budget)";
            if(block.I(Off.BudgetBench)!=percent)block.Set(Off.BudgetBench,percent);
            return bl2?"stock particle budget, fixed simulation detail":"fixed "+percent+"% cloth effort";
        }
        public bool RequestEnhanced(int game)
        {
            if(block==null || block.I(Off.Game)!=game)return false;
            int status=block.I(Off.EffectsStatus);
            if(status!=EffectsStatus.Ready && status!=EffectsStatus.Active)return false;
            foreach(var write in ModeView.Writes(PhysMode.Enhanced,Off.Enabled,Off.EffectsMode,Off.EffectsPromax))block.Set(write.Key,write.Value);
            return true;
        }
        public void Detach()
        {
            if (block != null) {
                try { if (ownsModeLock) {
                    if(block.I(Off.RateSchema)==1)block.Set(Off.RateBench,previousRate);
                    if(block.I(Off.BudgetSchema)==1)block.Set(Off.BudgetBench,previousBudget);
                    block.Set(Off.BenchmarkModeLock, 0);
                } }
                finally { block.Dispose(); block = null; ownsModeLock = false; }
            }
            haveLast = haveSteps = false;
        }
        public void Read()
        {
            // The reads before detach and after launcher exit can see a full ring of frames past the window.
            if(block==null || (SegmentComplete && !Keep))return;
            ReadSteps();
            uint total=(uint)block.I(Off.FramesTotal);
            if(!haveLast || total<last){last=total;haveLast=true;if(frames.Count>0)run.Restarts++;return;}
            uint count=total-last,gameClock=(uint)block.I(Off.ClockMs);   // the loader's clock, updated every 100 ms
            if(count==0){ClockSample(gameClock);return;}
            if(count>Off.FramesN){if(frames.Count>0)run.LostFrames+=(int)Math.Min(int.MaxValue,count-Off.FramesN);count=Off.FramesN;}   // (frames lost before the window begins, while loading or warming up, do not matter)
            var bytes=block.Bytes(Off.Frames,Off.FramesN*12);
            ClockSample(Math.Max(gameClock,BitConverter.ToUInt32(bytes,(int)((total-1)%(uint)Off.FramesN)*12+4)));
            // Recheck before consuming: if the producer lapped this snapshot, discard it and report the gap.
            uint after=(uint)block.I(Off.FramesTotal);
            if(after-total>(uint)Off.FramesN-count){if(frames.Count>0)run.LostFrames+=(int)Math.Min(count,(uint)int.MaxValue);last=total;return;}
            int mode=block.I(Off.Enabled)==0?0:block.I(Off.EffectsMode)==0?1:block.I(Off.EffectsPromax)!=0?3:2;
            int processor=block.I(Off.PhysXProcessor);
            bool onGpu=Processor.OnGpu(processor);
            if(Processor.IsKnown(processor)){string now=onGpu?"GPU":"CPU";if(run.PhysXProcessor==null || run.PhysXProcessor==now)run.PhysXProcessor=now;else run.PhysXProcessor="CPU and GPU";}
            int threadCount=mode==0?1:block.I(Off.Threads);
            int src=block.I(Off.FpsState);run.Source=(src&1)!=0?"Direct3D 9 Present":(src&2)!=0?"DXGI Present":"Present hook";
            for(uint k=total-count;k!=total;k++){
                int offset=(int)(k%(uint)Off.FramesN)*12;float ms=BitConverter.ToSingle(bytes,offset);uint t=BitConverter.ToUInt32(bytes,offset+4);
                if(firstFrame<0)firstFrame=clock.Elapsed.TotalSeconds;
                uint flags=BitConverter.ToUInt32(bytes,offset+8);
                bool hasModeInfo=(flags&0x80000000u)!=0;
                // Older v4 loaders only record whether the hook was enabled.
                int observedMode=hasModeInfo?(int)((flags>>1)&7):onGpu?BenchmarkRun.GpuMode:(flags&1)==0?0:Math.Max(1,mode);
                int observedThreads=hasModeInfo?(int)((flags>>8)&63):observedMode==0 || onGpu?1:threadCount;
                var frame=new BenchmarkFrame {Time=t,Ms=ms,Mode=observedMode,Threads=observedThreads,Attach=zeros.Count-1,
                    EffectsStatus=hasModeInfo?(int?)((flags>>4)&3):null};
                bool valid=!float.IsNaN(ms) && !float.IsInfinity(ms) && ms>0;
                if(run.SegmentSeconds>0){
                    if(!firstPresent.HasValue){if(!valid)continue;firstPresent=t;}
                    uint elapsed=t-firstPresent.Value;
                    // the timeline keeps the warm-up and whatever follows the window: comparison videos line runs up by frame over the whole capture
                    bool outside=elapsed<run.WarmupSeconds*1000u || elapsed>=(run.WarmupSeconds+run.SegmentSeconds)*1000u;
                    if(elapsed>=(run.WarmupSeconds+run.SegmentSeconds)*1000u){SegmentComplete=true;if(!Keep)break;}
                    if(outside){if(Keep && valid && timeline.Count<1000000)timeline.Add(frame);continue;}
                }
                if(Keep && valid && timeline.Count<1000000)timeline.Add(frame);
                if(run.SegmentSeconds==0 && clock.Elapsed.TotalSeconds-firstFrame<run.WarmupSeconds)continue;
                if(!valid){run.InvalidFrames++;continue;}
                if(frames.Count>=1000000){run.LostFrames++;continue;}
                frames.Add(frame);
            }
            last=total;
        }
        void ReadSteps()
        {
            uint total=(uint)block.I(Off.HistTotal);double now=WallClock.UnixMs();
            if(!haveSteps || total<lastStep){lastStep=total;haveSteps=true;lastStepPoll=now;return;}
            uint count=total-lastStep,room=(uint)Off.HistN-16;           // the slots the loader may be writing right now are left out (as the overlay does)
            if(count>room){run.LostPhysicsSteps+=(int)Math.Min(int.MaxValue,count-room);count=room;}
            if(count>0){
                var bytes=block.Bytes(Off.Hist,Off.HistN*8);
                // The ring has no times: the new steps are spread evenly over the time since the last poll (about 100 ms).
                uint i=0;
                for(uint k=total-count;k!=total;k++){
                    int offset=(int)(k%(uint)Off.HistN)*8;i++;
                    if(steps.Count>=2000000){run.LostPhysicsSteps++;continue;}
                    steps.Add(new PhysicsStep {UnixMs=lastStepPoll+(now-lastStepPoll)*i/count,Ms=BitConverter.ToSingle(bytes,offset),Flags=(int)(BitConverter.ToUInt32(bytes,offset+4)&3)});
                }
            }
            lastStep=total;lastStepPoll=now;
        }
        public void Save(string folder)
        {
            run.Summarize(frames);Directory.CreateDirectory(folder);
            // The clock of the connection the recorded frames came from: after a reconnect the last connection may have no frames or clock samples.
            int lastZero=frames.Count>0?frames[frames.Count-1].Attach:zeros.Count-1;
            if(lastZero>=0 && zeroSamples[lastZero]==0)for(int z=zeros.Count-1;z>=0;z--)if(zeroSamples[z]>0){lastZero=z;break;}
            if(lastZero>=0 && zeroSamples[lastZero]>0){run.ClockZeroUnixMs=zeros[lastZero];run.ClockSamples=zeroSamples[lastZero];}
            if(run.SegmentSeconds>0){
                // the window as recorded: from the first to the last recorded frame, each on its own connection's clock
                BenchmarkFrame? first=null,lastFrame=null;
                foreach(var f in frames)if(zeroSamples[f.Attach]>0){if(!first.HasValue)first=f;lastFrame=f;}
                if(!first.HasValue)steps.Clear();
                else {
                    double start=zeros[first.Value.Attach]+first.Value.Time;
                    double end=Math.Max(start+run.SegmentSeconds*1000.0,zeros[lastFrame.Value.Attach]+lastFrame.Value.Time+1);
                    if(run.Detected){start=run.BenchStartUnixMs-10000;end=run.BenchEndUnixMs+2000;}
                    steps.RemoveAll(step=>step.UnixMs<start || step.UnixMs>=end);
                }
            }
            using(var csv=new StreamWriter(Path.Combine(folder,"frames.csv"),false,new UTF8Encoding(false))){
                csv.WriteLine("game_clock_ms,frame_ms,mode,threads,effects_status");
                foreach(var f in frames)csv.WriteLine(f.Time+","+f.Ms.ToString("R",CultureInfo.InvariantCulture)+","+f.Mode+","+f.Threads+","+f.EffectsStatus);
            }
            if(KeepTimeline)using(var csv=new StreamWriter(Path.Combine(folder,"timeline.csv"),false,new UTF8Encoding(false))){
                // Present time of every frame on the video's clock; a connection without clock samples has no wall time.
                csv.WriteLine("unix_ms,frame_ms,mode");
                foreach(var f in timeline)if(zeroSamples[f.Attach]>0)csv.WriteLine((zeros[f.Attach]+f.Time).ToString("F3",CultureInfo.InvariantCulture)+","+f.Ms.ToString("R",CultureInfo.InvariantCulture)+","+f.Mode);
            }
            run.PhysicsSteps=steps.Count;
            using(var csv=new StreamWriter(Path.Combine(folder,"physics.csv"),false,new UTF8Encoding(false))){
                // flags: 1 parallel (the hook), 2 serial because there was too little work, 3 the original code (hook off)
                csv.WriteLine("unix_ms,step_ms,flags");
                foreach(var st in steps)csv.WriteLine(st.UnixMs.ToString("F3",CultureInfo.InvariantCulture)+","+st.Ms.ToString("R",CultureInfo.InvariantCulture)+","+st.Flags);
            }
            var json=new JavaScriptSerializer {MaxJsonLength=8*1024*1024};
            string path=Path.Combine(folder,"run.json"),temp=path+".tmp";
            File.WriteAllText(temp,json.Serialize(run),new UTF8Encoding(false));File.Move(temp,path);
        }
        public void Dispose(){Detach();}
    }
    // Drawn like the Live monitor's frame-rate history: same margins, grid steps, font and filled line.
    // Tabs in the top strip pick the view: FPS over time, average FPS per block of time, frames sorted
    // fastest to slowest, or the share of run time spent in each FPS band. Only the first works from
    // run.json alone; the others need the run's frames.csv.
    sealed class BenchmarkChart : Panel
    {
        float[] values=new float[0],smooth=new float[0],frames;
        // Mean frame time of each bucket, in ms. The chart shows it as FPS, moving-averaged so the line and cursor read steadily.
        public float[] Values{get{return values;}set{values=value??new float[0];smooth=Smoothed(values);}}
        // Every recorded frame time in ms (frames.csv), or null when the file is missing.
        public float[] Frames{get{return frames;}set{frames=value!=null && value.Length>0?value:null;Prepare();}}
        public float ScenePeak;                  // highest smoothed FPS over every saved run of this scene, so its runs share one scale
        public static float[] Smoothed(float[] ms)
        {
            int n=ms.Length;var fps=new float[n];
            for(int i=0;i<n;i++)fps[i]=ms[i]>0?1000f/ms[i]:0f;
            int half=Math.Max(0,(int)Math.Round(n*0.008));      // about 1.6% of the run wide
            if(half==0)return fps;
            var result=new float[n];
            for(int i=0;i<n;i++){int a=Math.Max(0,i-half),b=Math.Min(n-1,i+half);double sum=0;for(int k=a;k<=b;k++)sum+=fps[k];result[i]=(float)(sum/(b-a+1));}
            return result;
        }
        public static float[] ReadFrames(string folder)
        {
            try{
                string path=Path.Combine(folder,"frames.csv");var info=new FileInfo(path);
                if(!info.Exists || info.Length>96L*1024*1024)return null;
                var list=new List<float>();bool header=true;
                foreach(var line in File.ReadLines(path)){
                    if(header){header=false;continue;}
                    int a=line.IndexOf(',');if(a<0)continue;int b=line.IndexOf(',',a+1);if(b<0)b=line.Length;
                    float ms;if(float.TryParse(line.Substring(a+1,b-a-1),NumberStyles.Float,CultureInfo.InvariantCulture,out ms) && ms>0 && !float.IsInfinity(ms))list.Add(ms);
                }
                return list.Count>0?list.ToArray():null;
            }catch{return null;}
        }
        public BenchmarkRun Run;                 // the selected run, for the Info view
        public double Seconds;                   // captured frame time of the run, for the cursor's time readout
        enum View {Line,Blocks,Sorted,Info}
        View view=View.Line;
        readonly Rectangle[] tabs=new Rectangle[4];
        int hoverX=-1;
        // Derived from Frames: average FPS per block, frames sorted fastest first with their running share of
        // the run's time, and the run time spent in each FPS band.
        float[] blockFps=new float[0];int[] blockCount=new int[0];double blockSeconds=1,totalMs;
        float[] sortedFps=new float[0];double[] sortedTime=new double[0];
        public BenchmarkChart(){DoubleBuffered=true;ResizeRedraw=true;BackColor=Theme.Bg;}
        // A fixed set of axis tops (each divides evenly into the four grid steps), so runs with close FPS share one scale.
        // The axis top is four equal gridlines of a round number each, the smallest that holds the peak with 2% headroom (peak 224 gives 240,
        // not 320), so the line fills the chart and the labels stay whole numbers.
        static readonly int[] QuarterSteps={5,6,8,10,12,15,16,18,20,24,25,30,32,36,40,45,50,60,64,75,80,100,125,150,200,250,300,400,500};
        static float AxisMax(float peak)
        {
            float need=peak*1.02f;
            foreach(var q in QuarterSteps)if(4*q>=need)return 4*q;
            return (float)(Math.Ceiling(need/400.0)*400.0);
        }
        static readonly double[] BlockSteps={1,2,5,10,15,30,60,120,300};
        void Prepare()
        {
            blockFps=new float[0];blockCount=new int[0];sortedFps=new float[0];sortedTime=new double[0];totalMs=0;
            if(frames==null)return;
            foreach(var ms in frames)totalMs+=ms;
            // Blocks of whole seconds, at most about 120 of them, placed by the run's own frame time.
            blockSeconds=BlockSteps[BlockSteps.Length-1];foreach(var s in BlockSteps)if(totalMs/1000/s<=120){blockSeconds=s;break;}
            int count=Math.Max(1,(int)Math.Ceiling(totalMs/1000/blockSeconds));
            var time=new double[count];blockCount=new int[count];blockFps=new float[count];double t=0;
            foreach(var ms in frames){int b=Math.Min(count-1,(int)(t/1000/blockSeconds));blockCount[b]++;time[b]+=ms;t+=ms;}
            for(int b=0;b<count;b++)blockFps[b]=time[b]>0?(float)(1000*blockCount[b]/time[b]):0;
            var sorted=(float[])frames.Clone();Array.Sort(sorted);
            sortedFps=new float[sorted.Length];sortedTime=new double[sorted.Length];t=0;
            for(int i=0;i<sorted.Length;i++){t+=sorted[i];sortedFps[i]=1000f/sorted[i];sortedTime[i]=t/totalMs;}
        }
        string TabName(int i){return i==0?"Over time":i==1?(blockSeconds==1?"Per second":"Per "+blockSeconds.ToString("0")+" s"):i==2?"Sorted":"Info";}
        protected override void OnMouseMove(MouseEventArgs e)
        {
            base.OnMouseMove(e);
            bool onTab=false;foreach(var r in tabs)if(r.Contains(e.Location))onTab=true;
            Cursor=onTab?Cursors.Hand:Cursors.Default;
            if(e.X!=hoverX){hoverX=e.X;Invalidate();}
        }
        protected override void OnMouseLeave(EventArgs e){base.OnMouseLeave(e);if(hoverX!=-1){hoverX=-1;Invalidate();}}
        protected override void OnMouseDown(MouseEventArgs e)
        {
            base.OnMouseDown(e);
            for(int i=0;i<tabs.Length;i++)if(tabs[i].Contains(e.Location) && view!=(View)i){view=(View)i;Invalidate();}
        }
        // The cursor's readout: a bubble beside the point, kept inside the plot.
        static void Bubble(Graphics g,string label,float x,float y,int w,int top,float bottom)
        {
            using(var bold=new Font("Segoe UI",8.5f,FontStyle.Bold)){
                var size=g.MeasureString(label,bold);float bw=size.Width+12,bh=size.Height+4;
                float bx=x+12;if(bx+bw>w-2)bx=x-12-bw;if(bx<2)bx=2;
                float by=Math.Max(top+2,Math.Min(y-bh-8,bottom-bh-2));
                using(var back=new SolidBrush(Color.FromArgb(235,38,48,62)))using(var edge=new Pen(Theme.On))using(var ink=new SolidBrush(Theme.Bright)){
                    g.FillRectangle(back,bx,by,bw,bh);g.DrawRectangle(edge,bx,by,bw,bh);g.DrawString(label,bold,ink,bx+6,by+2);
                }
            }
        }
        static void Dot(Graphics g,float x,float y)
        {
            g.SmoothingMode=System.Drawing.Drawing2D.SmoothingMode.AntiAlias;
            using(var dot=new SolidBrush(Theme.Bright))g.FillEllipse(dot,x-4,y-4,8,8);
            g.SmoothingMode=System.Drawing.Drawing2D.SmoothingMode.None;
        }
        static void Guide(Graphics g,float x,int top,float bottom){using(var guide=new Pen(Color.FromArgb(120,Theme.Text)))g.DrawLine(guide,x,top,x,bottom);}
        static void FilledLine(Graphics g,PointF[] pts,float bottom)
        {
            int n=pts.Length;if(n<2)return;
            g.SmoothingMode=System.Drawing.Drawing2D.SmoothingMode.AntiAlias;
            using(var line=new Pen(Theme.On,2f))using(var fill=new SolidBrush(Color.FromArgb(40,Theme.On))){
                line.LineJoin=System.Drawing.Drawing2D.LineJoin.Round;
                var area=new PointF[n+2];pts.CopyTo(area,0);area[n]=new PointF(pts[n-1].X,bottom);area[n+1]=new PointF(pts[0].X,bottom);g.FillPolygon(fill,area);g.DrawLines(line,pts);
            }
            g.SmoothingMode=System.Drawing.Drawing2D.SmoothingMode.None;
        }
        protected override void OnPaint(PaintEventArgs e)
        {
            var g=e.Graphics;g.TextRenderingHint=System.Drawing.Text.TextRenderingHint.ClearTypeGridFit;
            int w=ClientSize.Width,h=ClientSize.Height,padL=36,padB=18,padT=26,padR=8,gw=w-padL-padR,gh=h-padB-padT;
            for(int i=0;i<tabs.Length;i++)tabs[i]=Rectangle.Empty;
            if(gw<10||gh<10)return;
            using(var f=new Font("Segoe UI",7.5f))using(var txt=new SolidBrush(Theme.Text))using(var grid=new Pen(Theme.Grid)){
                if(Values.Length==0 && !(view==View.Info && Run!=null)){using(var title=new Font("Segoe UI",10f,FontStyle.Bold))using(var centered=new StringFormat {Alignment=StringAlignment.Center})g.DrawString("Select a saved run to view FPS.",title,txt,new RectangleF(12,Math.Max(8,h/2-12),w-24,24),centered);return;}
                // View tabs, right-aligned in the top strip; the chosen one is bright and underlined.
                using(var tabFont=new Font("Segoe UI",8f)){
                    int tx=w-padR;
                    for(int i=tabs.Length-1;i>=0;i--){
                        string name=TabName(i);var size=TextRenderer.MeasureText(g,name,tabFont,Size.Empty,TextFormatFlags.NoPadding);
                        tx-=size.Width+12;tabs[i]=new Rectangle(tx,2,size.Width+12,padT-6);
                        bool chosen=(int)view==i;
                        TextRenderer.DrawText(g,name,tabFont,tabs[i],chosen?Theme.Bright:Theme.Text,TextFormatFlags.HorizontalCenter|TextFormatFlags.VerticalCenter|TextFormatFlags.NoPadding);
                        if(chosen)using(var mark=new Pen(Theme.On,2f))g.DrawLine(mark,tabs[i].Left+4,tabs[i].Bottom-1,tabs[i].Right-4,tabs[i].Bottom-1);
                        tx-=2;
                    }
                }
                float bottom=padT+gh;
                if(view!=View.Line && view!=View.Info && frames==null){
                    using(var centered=new StringFormat {Alignment=StringAlignment.Center})g.DrawString("This view needs the run's frames.csv, which was not found.",f,txt,new RectangleF(padL,padT+gh/2-8,gw,20),centered);
                    return;
                }
                bool inside=hoverX>=padL-6 && hoverX<=padL+gw+6;
                if(view==View.Line){
                    var fps=smooth;
                    float max=AxisMax(Math.Max(ScenePeak,fps.Length>0?fps.Max():0f));
                    FpsGrid(g,f,txt,grid,max,padL,padT,gw,gh);
                    Caption(g,f,txt,"start","FPS across the run (smoothed)","end",padL,gw,h);
                    int n=fps.Length;float step=n>1?(float)gw/(n-1):gw;
                    var pts=new PointF[n];for(int i=0;i<n;i++)pts[i]=new PointF(padL+i*step,padT+gh-gh*Math.Min(fps[i],max)/max);
                    FilledLine(g,pts,bottom);
                    if(inside && n>1){
                        int i=Math.Max(0,Math.Min(n-1,(int)Math.Round((hoverX-padL)*(n-1.0)/gw)));var p=pts[i];
                        Guide(g,p.X,padT,bottom);Dot(g,p.X,p.Y);
                        Bubble(g,fps[i].ToString("0")+" FPS"+(Seconds>0?"  ·  "+(Seconds*i/(n-1)).ToString("0.0")+" s":""),p.X,p.Y,w,padT,bottom);
                    }
                }
                else if(view==View.Blocks){
                    int n=blockFps.Length;
                    float max=AxisMax(Math.Max(ScenePeak,blockFps.Max()));
                    FpsGrid(g,f,txt,grid,max,padL,padT,gw,gh);
                    Caption(g,f,txt,"start","Average FPS in each "+(blockSeconds==1?"second":blockSeconds.ToString("0")+" s"),"end",padL,gw,h);
                    float bw=(float)gw/n,gap=bw>=5?1:0;int hover=inside?Math.Max(0,Math.Min(n-1,(int)((hoverX-padL)/bw))):-1;
                    using(var bar=new SolidBrush(Color.FromArgb(150,Theme.On)))using(var lit=new SolidBrush(Theme.On))
                        for(int b=0;b<n;b++){float bh=gh*Math.Min(blockFps[b],max)/max;g.FillRectangle(b==hover?lit:bar,padL+b*bw,bottom-bh,Math.Max(1,bw-gap),bh);}
                    float average=(float)(1000*frames.Length/totalMs);
                    using(var mean=new Pen(Theme.Bright){DashStyle=System.Drawing.Drawing2D.DashStyle.Dash}){float y=bottom-gh*Math.Min(average,max)/max;g.DrawLine(mean,padL,y,padL+gw,y);
                        string label="average "+average.ToString("0");using(var ink=new SolidBrush(Theme.Bright))g.DrawString(label,f,ink,padL+gw-g.MeasureString(label,f).Width,y-13);}
                    if(hover>=0){
                        double from=hover*blockSeconds,to=Math.Min(totalMs/1000,(hover+1)*blockSeconds);
                        float x=padL+(hover+.5f)*bw,y=bottom-gh*Math.Min(blockFps[hover],max)/max;
                        Bubble(g,blockFps[hover].ToString("0")+" FPS  ·  "+from.ToString("0")+"–"+to.ToString("0")+" s  ·  "+blockCount[hover].ToString("N0")+" frames",x,y,w,padT,bottom);
                    }
                }
                else if(view==View.Sorted){
                    // Fastest frames on the left; x is the share of run time, so a point reads "this much of the run was at least this fast".
                    int n=sortedFps.Length;
                    int cut=Array.FindIndex(sortedTime,v=>v>=.005);if(cut<0)cut=n-1;
                    float max=AxisMax(Math.Max(ScenePeak,sortedFps[cut]));
                    FpsGrid(g,f,txt,grid,max,padL,padT,gw,gh);
                    Caption(g,f,txt,"fastest","Frames sorted by FPS, across the share of run time","slowest",padL,gw,h);
                    using(var tick=new Pen(Color.FromArgb(70,Theme.Text)))foreach(var share in new[]{.5,.9,.99}){float x=padL+(float)(gw*share);g.DrawLine(tick,x,padT,x,bottom);g.DrawString((share*100).ToString("0")+"%",f,txt,x-(share>.95?24:8),padT);}
                    var pts=new PointF[gw+1];int k=0;
                    for(int c=0;c<=gw;c++){double share=(double)c/gw;while(k<n-1 && sortedTime[k]<share)k++;pts[c]=new PointF(padL+c,bottom-gh*Math.Min(sortedFps[k],max)/max);}
                    FilledLine(g,pts,bottom);
                    if(inside){
                        int c=Math.Max(0,Math.Min(gw,hoverX-padL));double share=(double)c/gw;int i=Array.BinarySearch(sortedTime,share);if(i<0)i=~i;i=Math.Min(n-1,i);
                        var p=pts[c];Guide(g,p.X,padT,bottom);Dot(g,p.X,p.Y);
                        Bubble(g,(share*100).ToString("0")+"% of the run at "+sortedFps[i].ToString("0")+" FPS or better",p.X,p.Y,w,padT,bottom);
                    }
                }
                else DrawInfo(g,w,h,padT);
            }
        }
        // Every setting and result the run saved, as label / value rows in as many columns as fit.
        void DrawInfo(Graphics g,int w,int h,int padT)
        {
            if(Run==null)return;
            var rows=Run.InfoRows();const int rowH=14,labelW=74;
            int top=padT+2,fit=Math.Max(1,(h-top-4)/rowH);
            int cols=Math.Max(1,Math.Min((rows.Count+fit-1)/fit,Math.Max(1,(w-12)/190)));
            int per=Math.Min(fit,(rows.Count+cols-1)/cols),colW=(w-12)/cols;
            const TextFormatFlags flags=TextFormatFlags.NoPadding|TextFormatFlags.EndEllipsis|TextFormatFlags.VerticalCenter|TextFormatFlags.NoPrefix;
            using(var label=new Font("Segoe UI",7.5f))using(var value=new Font("Segoe UI",7.5f,FontStyle.Bold))
                for(int i=0;i<rows.Count && i<cols*per;i++){
                    int x=6+(i/per)*colW,y=top+(i%per)*rowH;
                    TextRenderer.DrawText(g,rows[i][0],label,new Rectangle(x,y,labelW,rowH),Theme.Text,flags);
                    TextRenderer.DrawText(g,rows[i][1],value,new Rectangle(x+labelW,y,colW-labelW-8,rowH),Theme.Bright,flags);
                }
        }
        static void FpsGrid(Graphics g,Font f,Brush txt,Pen grid,float max,int padL,int padT,int gw,int gh)
        {
            float[] lines=gh<80?new[]{max,max*0.5f}:new[]{max,max*0.75f,max*0.5f,max*0.25f};
            foreach(var l in lines){int y=padT+(int)(gh-gh*l/max);g.DrawLine(grid,padL,y,padL+gw,y);g.DrawString(l.ToString("0"),f,txt,4,y-7);}
        }
        static void Caption(Graphics g,Font f,Brush txt,string left,string middle,string right,int padL,int gw,int h)
        {
            g.DrawString(left,f,txt,padL,h-15);
            g.DrawString(middle,f,txt,padL+gw/2-g.MeasureString(middle,f).Width/2,h-15);
            g.DrawString(right,f,txt,padL+gw-g.MeasureString(right,f).Width,h-15);
        }
    }
    sealed class ModePlan
    {
        public string Text; public string[] Modes;            // off, exact, enhanced, gpu: one run each, in this order
        public override string ToString(){return Text;}
        public static string Name(string mode){return mode=="off"?"Original PhysX":mode=="exact"?"UnhobbleX":mode=="gpu"?"NVIDIA GPU PhysX":"UnhobbleX+";}
        public static string HookMode(string mode){return mode=="exact"?"all":mode;}
        // The NVIDIA setting names a graphics card that can run this game's 32-bit GPU PhysX (an RTX 50 card only for the games on NVIDIA's list, GpuPhysXSupport): every run is then NVIDIA GPU
        // PhysX (the setting decides, the panel does not override it), where UnhobbleX has no effect.  Comparing GPU with the CPU modes takes two benchmarks, one with the setting on each.
        public static bool GpuAvailable(string game)
        {
            if(!Installer.HasNvidiaGpu() || Installer.PhysXOnGpu()!=true)return false;
            return GpuPhysXSupport.CanRun(Installer.PhysXGpuName(),game);
        }
        // What each scene launcher can start in: Arkham's scene keeps the game's own setting; Metro 2033 has no Enhanced (UnhobbleX+); Arkham City and Cryostasis reach it after launch.  gpu: GpuAvailable(game): then
        // the one plan is NVIDIA GPU PhysX, since the CPU modes need the NVIDIA setting on CPU.
        public static ModePlan[] For(TestScene scene){return For(scene,false);}
        public static ModePlan[] For(TestScene scene,bool gpu){return For(scene,gpu,false);}
        public static ModePlan[] For(TestScene scene,bool gpu,bool heavySegment)
        {
            if(gpu)return new[]{new ModePlan {Text="NVIDIA GPU PhysX (NVIDIA Control Panel setting)",Modes=new[]{"gpu"}}};
            if(scene.Game=="Arkham")return new[]{new ModePlan {Text="As set for the game",Modes=new[]{"exact"}}};
            bool enhanced=scene.Game=="BL2" || scene.Kind=="MafiaBenchmark" || scene.Kind=="MafiaDemoStreet" || scene.Game=="ME" || scene.Game=="MetroLL" || scene.Game=="ArkhamCity" || scene.Game=="Cryo";
            var plans=new List<ModePlan>{new ModePlan {Text="UnhobbleX",Modes=new[]{"exact"}},new ModePlan {Text="Original PhysX",Modes=new[]{"off"}}};
            if(enhanced)plans.Add(new ModePlan {Text="UnhobbleX+",Modes=new[]{"enhanced"}});
            plans.Add(new ModePlan {Text="Original PhysX, then UnhobbleX (series)",Modes=new[]{"off","exact"}});
            if(scene.Kind=="BL2Benchmark")plans.Add(new ModePlan {Text="UnhobbleX, then UnhobbleX+ (series)",Modes=new[]{"exact","enhanced"}});
            if(enhanced)plans.Add(new ModePlan {Text="Original PhysX, UnhobbleX, then UnhobbleX+ (series)",Modes=new[]{"off","exact","enhanced"}});
            return plans.ToArray();
        }
    }
    sealed class SteadyListView : ListView
    {
        public SteadyListView() { DoubleBuffered = true; }
    }
    // A native list box ignores DoubleBuffered: every resize erased it to white and then drew
    // the rows, so it blinked while the panel was dragged. Windows refuses WS_EX_COMPOSITED on a
    // list box (CreateWindowEx fails with error 87), so this one skips the erase and has the list
    // paint each frame into an off-screen buffer (WM_PRINTCLIENT), which is then copied in one go.
    sealed class BufferedListBox : ListBox
    {
        [System.Runtime.InteropServices.StructLayout(System.Runtime.InteropServices.LayoutKind.Sequential)]
        struct PaintStruct { public IntPtr Dc; public int Erase, Left, Top, Right, Bottom, Restore, IncUpdate; [System.Runtime.InteropServices.MarshalAs(System.Runtime.InteropServices.UnmanagedType.ByValArray, SizeConst = 32)] public byte[] Reserved; }
        [System.Runtime.InteropServices.DllImport("user32.dll")] static extern IntPtr BeginPaint(IntPtr window, out PaintStruct paint);
        [System.Runtime.InteropServices.DllImport("user32.dll")] static extern bool EndPaint(IntPtr window, ref PaintStruct paint);
        const int WM_ERASEBKGND = 0x0014, WM_PAINT = 0x000F, WM_PRINTCLIENT = 0x0318, PRF_CLIENT = 0x4;
        public BufferedListBox() { ResizeRedraw = true; }
        protected override void WndProc(ref Message m)
        {
            if (m.Msg == WM_ERASEBKGND)
            {
                // Rows are drawn whole, so skipping their erase is what stops the blink. But scrolling shifts the pixels and draws the new
                // rows itself, relying on the erase for the empty space under the last row: fill only that, or it keeps stale (black) pixels.
                int rows = Math.Max(0, Items.Count - TopIndex), bottom = DrawMode == DrawMode.Normal ? 0 : rows * ItemHeight;
                if (bottom < ClientSize.Height && m.WParam != IntPtr.Zero)
                    using (var g = Graphics.FromHdc(m.WParam)) using (var brush = new SolidBrush(Enabled ? BackColor : SystemColors.Control))
                        g.FillRectangle(brush, 0, bottom, ClientSize.Width, ClientSize.Height - bottom);
                m.Result = (IntPtr)1; return;
            }
            if (m.Msg == WM_PAINT && m.WParam == IntPtr.Zero && IsHandleCreated && ClientSize.Width > 0 && ClientSize.Height > 0)
            {
                PaintStruct paint; IntPtr dc = BeginPaint(Handle, out paint);
                try {
                    if (dc != IntPtr.Zero)
                        using (var buffer = BufferedGraphicsManager.Current.Allocate(dc, ClientRectangle)) {
                            buffer.Graphics.Clear(Enabled ? BackColor : SystemColors.Control);
                            IntPtr back = buffer.Graphics.GetHdc();
                            try { var print = Message.Create(Handle, WM_PRINTCLIENT, back, (IntPtr)PRF_CLIENT); DefWndProc(ref print); }
                            finally { buffer.Graphics.ReleaseHdc(back); }
                            buffer.Render();
                        }
                } finally { EndPaint(Handle, ref paint); }
                m.Result = IntPtr.Zero; return;
            }
            base.WndProc(ref m);
        }
    }

    sealed class BenchmarksView : UserControl
    {
        internal static string ResultsRootOverride = null;
        // The fixed UnhobbleX+ / Max cloth effort (percent) every benchmark run is locked to: the Live monitor's Physics budget setting (default 70).
        internal static int FixedBudget = 70;
        // scene, game, seconds, output, launcher hook mode (off / all / enhanced), cleanup receipt, Metro SSAA
        internal static Func<TestScene,GameInfo,int,DataReceivedEventHandler,string,string,string,Process> LauncherOverride = null;
        internal static string ResultsRoot {get{return ResultsRootOverride??DataFolder.In("benchmarks","panel-runs");}}
        readonly RatePicker frameRate=new RatePicker(true);
        readonly Label frameRateLabel=new Label {Text="Benchmark frame rate"};
        readonly Panel content=new BufferedContentPanel();
        readonly ResizeLayoutScheduler resizeLayout;
        ControlBoundsBatch layoutBounds;
        bool layingOut;
        readonly ListBox choices=new BufferedListBox {IntegralHeight=false,HorizontalScrollbar=true};
        readonly PhysXChip gpuChip=new PhysXChip();
        readonly ListView history=new SteadyListView {View=View.Details,FullRowSelect=true,MultiSelect=false,HideSelection=false};
        readonly Label title=new Label {Text="Benchmarks"},intro=new Label(),description=new SteadyLabel(),state=new Label(),savedTitle=new Label {Text="Saved runs"},review=new Label(),durationLabel=new Label {Text="Maximum scene time (seconds)"},warmupLabel=new Label {Text="Warm-up after first frames (seconds)"},modeLabel=new Label {Text="Mode"};
        readonly NumericUpDown duration=new NumericUpDown {Minimum=5,Maximum=1800,Value=600},warmup=new NumericUpDown {Minimum=0,Maximum=120,Value=15};
        readonly ComboBox modePicker=new ComboBox {DropDownStyle=ComboBoxStyle.DropDownList};
        readonly Label displayLabel=new Label {Text="Display"};
        readonly ComboBox displayPicker=new ComboBox {DropDownStyle=ComboBoxStyle.DropDownList};
        readonly Label metroSsaaLabel=new Label {Text="SSAA",Visible=false};
        readonly ComboBox metroSsaaPicker=new ComboBox {DropDownStyle=ComboBoxStyle.DropDownList,AccessibleName="SSAA",Visible=false};
        readonly CheckBox backgroundLaunch=new CheckBox();
        readonly CheckBox autoDetect=new CheckBox {Text="Find the benchmark's start and end automatically from PhysX activity",Checked=true};
        readonly CheckBox video=new CheckBox {Text="Record video of each run (for comparison clips)"};
        readonly CheckBox videoSound=new CheckBox {Text="Include sound (everything the PC plays)",Checked=true,Enabled=false};
        readonly Button launch=new Button {Text="Run and record benchmark"},refresh=new Button {Text="Refresh"},folder=new Button {Text="Open results folder"},deleteRun=new Button {Text="Delete run",Enabled=false},deleteAll=new Button {Text="Delete all",Enabled=false},stop=new Button {Text="Stop recording",Enabled=false};
        readonly BenchmarkChart chart=new BenchmarkChart();
        readonly BackgroundWorker discovery=new BackgroundWorker(),worker=new BackgroundWorker {WorkerReportsProgress=true},historyWorker=new BackgroundWorker();
        readonly ReadableToolTip tips=new ReadableToolTip {InitialDelay=450,AutoPopDelay=15000};
        List<GameInfo> found=new List<GameInfo>();BenchmarkChoice previousChoice;bool gpu;bool? previousGpu;DateTime gpuChecked;string gpuGame;bool closing,reviewPending;volatile bool stopRequested;string activeFolder,chartFolder;float scale=1;
        public Func<bool> LaunchAllowed;
        // The selected game is found but UnhobbleX isn't set up in it: the benchmark still runs (it adds UnhobbleX for the run). See SetupNotice.
        readonly LinkLabel setupNote=SetupNotice.Create();bool setupNeeded;
        public event EventHandler BusyChanged;
        public bool IsBusy {get{return worker.IsBusy;}}
        sealed class Request {public int Rate;public BenchmarkChoice Choice;public GameInfo Game;public int Seconds,Warmup,Window;public string[] Modes;public bool Video,VideoSound,BackgroundLaunch,Auto;public string DisplayMode,MetroSsaa;}
        public BenchmarksView()
        {
            resizeLayout = new ResizeLayoutScheduler(this, LayoutPage);
            Font=new Font("Segoe UI",9);BackColor=Color.FromArgb(244,246,249);AutoScroll=true;
            using(var g=CreateGraphics())scale=g.DpiX/96f;
            title.Font=new Font(Font.FontFamily,14,FontStyle.Bold);savedTitle.Font=new Font(Font,FontStyle.Bold);
            intro.Text="Choose a benchmark. Runs are saved automatically for review.";
            foreach(var c in BenchmarkChoice.Catalog())choices.Items.Add(c);
            history.Columns.Add("Recorded (UTC)",135);history.Columns.Add("Game / scene",205);history.Columns.Add("Average FPS",85);history.Columns.Add("1% low",60);history.Columns.Add("Status",125);
            description.BackColor=Color.White;state.ForeColor=Color.DimGray;review.ForeColor=Color.DimGray;
            Controls.Add(content);content.Controls.AddRange(new Control[]{title,intro,gpuChip,frameRateLabel,frameRate,choices,description,durationLabel,duration,warmupLabel,warmup,modeLabel,modePicker,autoDetect,video,videoSound,setupNote,launch,stop,refresh,state,savedTitle,history,review,chart,folder,deleteRun,deleteAll});
            SceneLauncher.ConfigureDisplay(displayPicker,tips);content.Controls.AddRange(new Control[]{displayLabel,displayPicker});tips.SetToolTip(displayLabel,tips.GetToolTip(displayPicker));
            SceneLauncher.ConfigureMetroSsaa(metroSsaaLabel,metroSsaaPicker,tips);content.Controls.AddRange(new Control[]{metroSsaaLabel,metroSsaaPicker});
            SceneLauncher.ConfigureBackgroundLaunch(backgroundLaunch,tips);content.Controls.Add(backgroundLaunch);
            displayPicker.SelectedIndexChanged+=delegate{backgroundLaunch.Enabled=!IsBusy && displayPicker.SelectedIndex!=2;};
            backgroundLaunch.CheckedChanged+=delegate{if(backgroundLaunch.Checked)video.Checked=false;};
            video.CheckedChanged+=delegate{if(video.Checked)backgroundLaunch.Checked=false;videoSound.Enabled=video.Enabled && video.Checked;};
            video.EnabledChanged+=delegate{videoSound.Enabled=video.Enabled && video.Checked;};
            // Keep wrapping consistent with TextRenderer measurements, including offscreen previews.
            foreach(var label in content.Controls.OfType<Label>())label.UseCompatibleTextRendering=false;
            tips.SetToolTip(choices,"Choose a benchmark, scripted workload, recorded take, or manual checkpoint.");
            tips.SetToolTip(duration,"Maximum scene time, including loading. Temporary settings are restored after exit. Some scenes have a minimum run time.");
            tips.SetToolTip(autoDetect,"Starts the recorded stretch when the game's hooked PhysX stage begins sustained work and ends it when that work stops, instead of using a fixed window after the first frame. Needs a loader that reports PhysX steps; otherwise the fixed window is used. The detected span is saved in run.json and capture.json.");
            tips.SetToolTip(warmup,"Wait this many seconds after the first frames before recording. Loading screens and menus shown later are included in the results.");
            frameRate.SetHelp(tips,"Overrides all modes in this series. Follow mode settings uses this game's saved limits. VSync and unsupported engine caps can still apply.");
            tips.SetToolTip(launch,"Start the scene and save frame timings and a summary. Restarts the game if it is running; temporary settings are restored after exit.");
            tips.SetToolTip(stop,"Stop recording frames and save a partial result. The scene keeps running and restores your settings when it closes.");
            modePicker.DropDown+=FitDropDown;displayPicker.DropDown+=FitDropDown;   // the open list as wide as its longest entry
            tips.SetToolTip(modePicker,"Choose a starting mode, or record a series with one run per mode. A series uses the same scene settings for each run.");
            bool haveFfmpeg=BenchmarkVideo.Ffmpeg!=null;video.Enabled=haveFfmpeg;if(!haveFfmpeg)video.Text+=" — needs ffmpeg";
            tips.SetToolTip(video,haveFfmpeg?"Save capture.mkv in each run's folder using the GPU video encoder. Keep the game on the main display; recording keeps it above other windows. timeline.csv links frames to the video clock.":"Install ffmpeg in PATH or C:\\ffmpeg\\bin, or set FFMPEG to its full path.");
            tips.SetToolTip(videoSound,"Record what the default playback device plays while the video records, and add it to capture.mkv. This is every sound on the PC, not only the game's: notification sounds and music end up in the video too.");
            tips.SetToolTip(history,"Choose a saved run to see its frame times, FPS, modes, threads and any recording issues. Raw results are in frames.csv and run.json.\n\nA run that had a problem shows [?] in Status: click it, or press Enter, to see what went wrong and what to do.");
            // The Status cell of a run that had a problem carries a [?] that explains it (RunExplanation.cs); the other cells draw as usual.
            history.OwnerDraw=true;
            history.DrawColumnHeader+=delegate(object sender,DrawListViewColumnHeaderEventArgs e){e.DrawDefault=true;};
            history.DrawItem+=delegate(object sender,DrawListViewItemEventArgs e){};   // Details view: the cells below draw the whole row
            history.DrawSubItem+=DrawHistoryCell;
            history.MouseClick+=delegate(object sender,MouseEventArgs e){if(e.Button!=MouseButtons.Left)return;var hit=history.HitTest(e.Location);if(hit.Item!=null && ProblemRun(hit.Item) && hit.Item.SubItems.Count>StatusColumn && HelpTarget(hit.Item.SubItems[StatusColumn].Bounds).Contains(e.Location))ExplainRun(hit.Item);};
            history.MouseMove+=delegate(object sender,MouseEventArgs e){var hit=history.HitTest(e.Location);bool over=hit.Item!=null && ProblemRun(hit.Item) && hit.Item.SubItems.Count>StatusColumn && HelpTarget(hit.Item.SubItems[StatusColumn].Bounds).Contains(e.Location);var cursor=over?Cursors.Hand:Cursors.Default;if(history.Cursor!=cursor)history.Cursor=cursor;};
            history.KeyDown+=delegate(object sender,KeyEventArgs e){if((e.KeyCode==Keys.Enter || e.KeyCode==Keys.F1) && history.SelectedItems.Count>0 && ProblemRun(history.SelectedItems[0])){e.Handled=true;ExplainRun(history.SelectedItems[0]);}};
            // Selection colours follow focus, and the owner-drawn cell has to repaint with the rest of the row.
            history.GotFocus+=delegate{history.Invalidate();};history.LostFocus+=delegate{history.Invalidate();};
            tips.SetToolTip(folder,"Open the selected run's folder, or the benchmark history folder if no run is selected.");tips.SetToolTip(refresh,"Refresh installed games and saved benchmark records.");
            tips.SetToolTip(durationLabel,tips.GetToolTip(duration));
            tips.SetToolTip(warmupLabel,tips.GetToolTip(warmup));
            tips.SetToolTip(modeLabel,tips.GetToolTip(modePicker));
            tips.SetToolTip(savedTitle,tips.GetToolTip(history));
            tips.SetToolTip(review,"Average: FPS across the recorded frames.\n1% low: FPS from the slowest 1% of frames.\nWorst: the longest frame, in milliseconds.\n\nSkipped: records lost or beyond capture limits.\nInvalid: unusable samples left out.\nModes and threads: the settings seen during recording.");
            state.TextChanged+=delegate{tips.SetToolTip(state,state.Text);};
            choices.SelectedIndexChanged+=delegate{UpdateSelection();};autoDetect.CheckedChanged+=delegate{SwapLength();UpdateSelection();};duration.ValueChanged+=delegate{UpdateSelection();};warmup.ValueChanged+=delegate{UpdateSelection();};Resize+=delegate{if(!layingOut)resizeLayout.Request();};launch.Click+=delegate{StartRun();};stop.Click+=delegate{stopRequested=true;stop.Enabled=false;state.Text="Recording stopped. The partial run will be saved after the game closes and restores settings…";};
            refresh.Click+=delegate{RefreshData();};history.SelectedIndexChanged+=delegate{RequestReview();};folder.Click+=delegate{try{string path=SelectedRunFolder();Directory.CreateDirectory(path);Process.Start(new ProcessStartInfo(path){UseShellExecute=true});}catch(Exception ex){state.Text=ex.Message;}};
            deleteRun.Click+=delegate{DeleteRuns(false);};deleteAll.Click+=delegate{DeleteRuns(true);};history.SelectedIndexChanged+=delegate{UpdateDeleteButtons();};
            tips.SetToolTip(deleteRun,"Delete the selected saved run: its frame data, summary and any recorded video.");tips.SetToolTip(deleteAll,"Delete every saved benchmark run.");
            discovery.DoWork+=delegate(object sender,DoWorkEventArgs e){e.Result=GameDiscovery.Read(false);};
            discovery.RunWorkerCompleted+=delegate(object sender,RunWorkerCompletedEventArgs e){if(closing)return;if(e.Error==null){found=((GameDiscovery.Snapshot)e.Result).Games;scanned=true;choices.Invalidate();}else state.Text="Game discovery failed: "+e.Error.Message;UpdateSelection();};
            historyWorker.DoWork+=delegate(object sender,DoWorkEventArgs e){e.Result=ReadHistory();};
            historyWorker.RunWorkerCompleted+=delegate(object sender,RunWorkerCompletedEventArgs e){if(closing)return;if(e.Error!=null){state.Text="Could not read records: "+e.Error.Message;return;}history.BeginUpdate();try{history.Items.Clear();foreach(var pair in (List<KeyValuePair<string,BenchmarkRun>>)e.Result){var r=pair.Value;var row=new ListViewItem(new[]{r.StartedUtc,r.Game+" · "+r.Scene+(r.RequestedMode!=null?" · "+ModePlan.Name(r.RequestedMode)+(r.SeriesId!=null?" (series "+(r.SeriesIndex+1)+"/"+r.SeriesCount+")":""):""),Number(r.AverageFps),Number(r.Low1Fps),r.Status});row.Tag=pair;history.Items.Add(row);}if(history.Items.Count>0)history.Items[0].Selected=true;}finally{history.EndUpdate();}UpdateDeleteButtons();ReviewSelection();};
            worker.DoWork+=RecordRun;
            worker.ProgressChanged+=delegate(object sender,ProgressChangedEventArgs e){if(!closing && !stopRequested)state.Text=(string)e.UserState;};
            worker.RunWorkerCompleted+=delegate(object sender,RunWorkerCompletedEventArgs e){if(closing)return;stop.Enabled=false;choices.Enabled=duration.Enabled=warmup.Enabled=modePicker.Enabled=frameRate.Enabled=displayPicker.Enabled=true;backgroundLaunch.Enabled=displayPicker.SelectedIndex!=2;video.Enabled=BenchmarkVideo.Ffmpeg!=null;autoDetect.Enabled=true;state.Text=e.Error==null?(string)e.Result:"Recording failed: "+e.Error.Message;UpdateSelection();LoadHistory();if(BusyChanged!=null)BusyChanged(this,EventArgs.Empty);};
            GameListDrawing.Use(choices);
            choices.HorizontalExtent=GameListDrawing.Width(choices,choices.Items.Cast<object>().Select(i=>i.ToString()));
            choices.DrawItem+=delegate(object sender,DrawItemEventArgs e){if(e.Index>=0){var c=(BenchmarkChoice)choices.Items[e.Index];GameListDrawing.Draw(choices,e,c.ToString(),Missing(c));}};
            choices.SelectedIndex=0;RefreshData();LayoutPage();
        }
        static string Number(double d){return d>0?d.ToString("0.0",CultureInfo.CurrentCulture):"—";}
        // Game discovery has run and did not find this game. Before its first result nothing is marked, so the list does not flash grey on opening.
        bool scanned;
        bool Missing(BenchmarkChoice c){return scanned && !found.Any(g=>Installer.IsSceneGame(g.Def,c.AppId,c.Scene.Game) && !string.IsNullOrEmpty(g.Dir));}
        BenchmarkChoice Selected {get{return choices.SelectedItem as BenchmarkChoice;}}
        GameInfo Installed {get{return Selected==null?null:found.FirstOrDefault(g=>Installer.IsSceneGame(g.Def,Selected.AppId,Selected.Scene.Game) && !string.IsNullOrEmpty(g.Dir));}}
        public void RefreshData(){if(closing)return;if(!discovery.IsBusy)GameDiscovery.Start(discovery,false);LoadHistory();UpdateSelection();}
        void LoadHistory(){if(!historyWorker.IsBusy)GameDiscovery.Start(historyWorker,null);}
        public void RefreshState(){UpdateSelection();}
        // The spinner is the fixed window (60 s) or, with automatic detection, the longest benchmark to score (600 s); each keeps its own value.
        decimal otherLength=60;
        void SwapLength(){decimal now=duration.Value;duration.Value=Math.Min(duration.Maximum,Math.Max(duration.Minimum,otherLength));otherLength=now;}
        void UpdateSelection()
        {
            if(closing || IsDisposed || Disposing)return;UpdateDeleteButtons();
            var c=Selected;
            metroSsaaLabel.Visible=metroSsaaPicker.Visible=c!=null && SceneLauncher.SupportsMetroSsaa(c.Scene);
            metroSsaaPicker.Enabled=!IsBusy;
            if(c==null)return;var game=Installed;
            duration.Minimum=BenchmarkChoice.MinimumWindow;
            if(DateTime.UtcNow>gpuChecked || gpuGame!=c.Scene.Game){gpuChecked=DateTime.UtcNow.AddSeconds(3);gpuGame=c.Scene.Game;gpu=ModePlan.GpuAvailable(gpuGame);}       // (the NVIDIA setting changes outside the panel)
            if(previousChoice!=c || previousGpu!=gpu){
                previousChoice=c;previousGpu=gpu;modePicker.Items.Clear();modePicker.Items.AddRange(ModePlan.For(c.Scene,gpu,false));modePicker.SelectedIndex=0;
            }
            bool customTiming=c.Take==null && !c.Flyby;
            bool auto=autoDetect.Checked && customTiming;
            durationLabel.Text=auto?"Longest benchmark to record (seconds)":"Recorded window (seconds)";
            warmupLabel.Text=auto?"Warm-up after PhysX starts (seconds)":"Warm-up after first frames (seconds)";
            autoDetect.Visible=duration.Visible=durationLabel.Visible=warmup.Visible=warmupLabel.Visible=!c.Flyby;
            autoDetect.Enabled=duration.Enabled=warmup.Enabled=!IsBusy && customTiming;
            video.Enabled=!IsBusy && BenchmarkVideo.Ffmpeg!=null;
            string location=game==null?"Locate this game under Games / install to enable launching.":game.Dir;
            string timing=c.Scene.Kind=="BL2Benchmark"
                ?"\nBloodshot Stronghold flythrough with PhysX High. The game exits after its 85 s benchmark timer. Keep warm-up and recording within that time."
                :" The scene has a "+(auto?c.AutoLimitFor((int)warmup.Value,(int)duration.Value):c.LimitFor((int)warmup.Value,(int)duration.Value))+" s time limit.";
            description.Text=c.GameName+" · "+c.Name+"\n"+(c.Manual?"Manual checkpoint run — play the same route each time.":c.Scene.Id=="benchmark"?"Built-in benchmark":"Automatic scripted workload")+"\n"+(c.Scene.Verified?"Scene launch verified.":"Experimental launcher — verify the scene in game.")+"\n"+location+(auto?"\nRecords from "+(int)warmup.Value+" s after the game's PhysX work starts until it stops (at most "+(int)duration.Value+" s), so loading screens and menus are left out. If no PhysX activity is found, the fixed "+(int)duration.Value+" s window after the first timed frame is used.":"\nRecords a "+(int)duration.Value+" s window, starting "+(int)warmup.Value+" s after the first timed frame on the game's own clock, so runs with the same warm-up and window cover the same stretch.")+timing+" Observed modes and threads are saved."+(c.Scene.Game=="BL2"?"\nUnhobbleX+ uses stock particle budgets and fixed simulation detail for this benchmark.":c.Scene.Kind=="MafiaBenchmark"?"\nUnhobbleX+ runs at a fixed "+FixedBudget+"% cloth effort (Live monitor, Physics budget), so results compare across PCs.":c.Scene.Game=="ArkhamCity"?"\nUnhobbleX+ (experimental) simplifies dense smoke and uses a fixed "+FixedBudget+"% cloth solver effort. Cloth updates every other frame when frame rate allows. Smoke and cloth motion can change.":c.Scene.Game=="Cryo"?"\nUnhobbleX+ (experimental) leaves out the water's farthest SPH neighbours; it is switched on a few seconds after launch, inside the warm-up. Water motion can differ slightly.":"")
                +(gpu?"\n\n"+GpuNotice.Benchmarks:"");
            if(gpu)gpuChip.SetCard(Installer.PhysXGpuName());
            if(gpuChip.Visible!=gpu){gpuChip.Visible=gpu;}
            if(c.Take!=null)description.Text=c.GameName+" · "+c.Name+"\nRecorded take ("+c.Take.Measured.ToString("0.0")+" s). "+
                c.TakeDescription+
                "\n"+location+(gpu?"\n\n"+GpuNotice.Benchmarks:"");
            if(c.Flyby)description.Text=c.GameName+" · "+c.Name+"\n"+c.Scene.Description+"\nRecords "+BenchmarkChoice.FlybyWindow+" seconds after a "+BenchmarkChoice.FlybyWarmup+"-second warm-up from the first timed frame.\n"+location;
            bool meQuick=c.Scene.Game!="ME" || SceneLauncher.CanStartMirrorScene;
            if(!meQuick)description.Text+=c.Flyby?"\n\n"+SceneLauncher.MeQuickLaunchNote:"\nStarts at the game's main menu: load this checkpoint from Chapters yourself.";
            launch.Enabled=!IsBusy && game!=null && (LaunchAllowed==null || LaunchAllowed()) && (meQuick || !c.Flyby);
            setupNeeded=SetupNotice.Needed(game);if(setupNeeded)SetupNotice.Update(setupNote,SetupNotice.Text(c.GameName,c.Manual?"this checkpoint run":"this benchmark"));
            if(setupNote.Visible!=setupNeeded)setupNote.Visible=setupNeeded;
            if(game!=null && game.Running)launch.Text="Restart game and record benchmark";else launch.Text="Run and record benchmark";
            LayoutPage();
        }
        void StartRun()
        {
            if(closing || Disposing || IsDisposed)return;
            if(IsBusy || Installed==null || (LaunchAllowed!=null && !LaunchAllowed()))return;
            var game=Installed;var choice=Selected;
            try{Installer.Inspect(game);}catch(Exception ex){state.Text="Could not check this game: "+ex.Message;return;}
            if(game.Running && MessageBox.Show("Restart "+choice.GameName+" for this benchmark? Unsaved gameplay will be lost.","Run benchmark",MessageBoxButtons.YesNo,MessageBoxIcon.Question)!=DialogResult.Yes)return;
            var plan=(ModePlan)modePicker.SelectedItem??ModePlan.For(choice.Scene,gpu,false)[0];
            stopRequested=false;activeFolder=null;choices.Enabled=duration.Enabled=warmup.Enabled=modePicker.Enabled=frameRate.Enabled=displayPicker.Enabled=backgroundLaunch.Enabled=video.Enabled=autoDetect.Enabled=false;stop.Enabled=true;
            bool auto=autoDetect.Checked && choice.Take==null && !choice.Flyby;
            int warmupSeconds=choice.Flyby?BenchmarkChoice.FlybyWarmup:choice.Take==null?(int)warmup.Value:0;
            int windowSeconds=choice.Flyby?BenchmarkChoice.FlybyWindow:choice.Take==null?(int)duration.Value:0;
            int sceneSeconds=auto?choice.AutoLimitFor(warmupSeconds,windowSeconds):choice.LimitFor(warmupSeconds,choice.Take==null?windowSeconds:(int)Math.Ceiling(choice.Take.Duration)+5);
            string metroSsaa=SceneLauncher.SupportsMetroSsaa(choice.Scene)?(string)metroSsaaPicker.SelectedItem:null;
            state.Text="Preparing benchmark…";GameDiscovery.Start(worker,new Request {Rate=frameRate.BenchmarkWord,Choice=choice,Game=game,Seconds=sceneSeconds,Warmup=warmupSeconds,Window=windowSeconds,Modes=plan.Modes,DisplayMode=SceneLauncher.DisplayModes[displayPicker.SelectedIndex],MetroSsaa=metroSsaa,BackgroundLaunch=backgroundLaunch.Checked && displayPicker.SelectedIndex!=2,Video=video.Checked && BenchmarkVideo.Ffmpeg!=null,VideoSound=videoSound.Checked,Auto=auto});UpdateSelection();if(BusyChanged!=null)BusyChanged(this,EventArgs.Empty);
        }
        static Block FindBlock(GameInfo game,DateTime started,HashSet<int> before)
        {
            string exe=game.Def.Exe;foreach(var p in Process.GetProcessesByName(Path.GetFileNameWithoutExtension(exe)))using(p){try{
                if(before.Contains(p.Id))continue;
                bool checkedProcess=true;
                // A game Steam relaunched can refuse every handle to itself (Metro 2033): then the control block's loader folder must be the game's.
                try{if(p.StartTime.ToUniversalTime()<started.AddSeconds(-2) || !string.Equals(Path.GetFullPath(p.MainModule.FileName),Path.GetFullPath(Path.Combine(game.Dir,exe)),StringComparison.OrdinalIgnoreCase))continue;}catch(Win32Exception){checkedProcess=false;}
                var b=Block.TryOpen(p.Id,exe);if(b==null)continue;
                if(checkedProcess || string.Equals(Path.GetFullPath(b.Dir()).TrimEnd('\\'),Path.GetFullPath(game.LoaderDir).TrimEnd('\\'),StringComparison.OrdinalIgnoreCase))return b;
                b.Dispose();
            }catch{}}
            return null;
        }
        // Without a handle (see FindBlock) HasExited throws; the thread list needs none, and an exited process kept open by another has no threads.
        static bool Alive(int pid){try{using(var p=Process.GetProcessById(pid)){try{return !p.HasExited;}catch(Win32Exception){return p.Threads.Count>0;}}}catch{return false;}}
        static string LoaderHash(string directory)
        {
            try{string path=Path.Combine(directory,"PhysXLoader.dll");if(File.Exists(path))using(var sha=SHA256.Create())return BitConverter.ToString(sha.ComputeHash(File.ReadAllBytes(path))).Replace("-","");}catch{}
            return null;
        }
        // A series is only comparable when every run scores the same stretch of the scene. Detected spans differ by a fraction of a second
        // between modes, so each run is trimmed to the shortest scored length (seconds from its first scored frame) and its numbers recomputed.
        static void MatchSeriesLength(List<BenchmarkRun> runs)
        {
            // The first timed frame and the first sustained physics step are
            // different anchors. Never trim only the detected subset.
            if(runs.Any(r=>!r.Detected || r.Frames<=0))return;
            var set=runs;
            if(set.Count<2)return;
            var data=new Dictionary<BenchmarkRun,List<BenchmarkFrame>>();double shortest=double.MaxValue;
            foreach(var r in set){
                string file=Path.Combine(ResultsRoot,r.Id,"frames.csv");if(!File.Exists(file))return;
                var list=new List<BenchmarkFrame>();
                foreach(var line in File.ReadAllLines(file).Skip(1)){
                    var c=line.Split(',');if(c.Length<4)continue;
                    list.Add(new BenchmarkFrame {Time=uint.Parse(c[0],CultureInfo.InvariantCulture),Ms=float.Parse(c[1],CultureInfo.InvariantCulture),Mode=int.Parse(c[2],CultureInfo.InvariantCulture),Threads=int.Parse(c[3],CultureInfo.InvariantCulture),EffectsStatus=c.Length>4&&c[4].Length>0?(int?)int.Parse(c[4],CultureInfo.InvariantCulture):null});
                }
                if(list.Count<2)return;
                data[r]=list;
            }
            // The end of a benchmark is a sharp cut in every mode, but a slow run (Original PhysX) can step the stage at its loading rate
            // for a few seconds, which puts its detected start early. A time-based scene lasts the same time in every mode, so a run whose
            // span is over a second longer than the series' typical one starts later by the excess.
            var spans=set.Select(r=>r.BenchEndUnixMs-r.BenchStartUnixMs).OrderBy(x=>x).ToList();double typical=spans[(spans.Count-1)/2];
            foreach(var r in set){
                double excess=(r.BenchEndUnixMs-r.BenchStartUnixMs)-typical;if(excess<=1000)continue;
                var list=data[r];uint first=list[0].Time;int drop=list.FindIndex(f=>f.Time-first>=excess);if(drop<=0||list.Count-drop<2)continue;
                data[r]=list.GetRange(drop,list.Count-drop);r.BenchStartUnixMs+=excess;
                r.Note+="\nStart moved "+(excess/1000).ToString("0.0",CultureInfo.InvariantCulture)+" s later to match the series' benchmark length (PhysX stepped early, during loading).";
            }
            foreach(var r in set)shortest=Math.Min(shortest,(double)(data[r][data[r].Count-1].Time-data[r][0].Time));
            var json=new JavaScriptSerializer {MaxJsonLength=8*1024*1024};
            foreach(var r in set){
                var list=data[r];uint first=list[0].Time;
                int keep=list.FindLastIndex(f=>f.Time-first<=shortest)+1;
                if(keep<list.Count){list=list.GetRange(0,keep);r.Note+="\nScored length matched to the shortest run of the series: "+(shortest/1000).ToString("0.0",CultureInfo.InvariantCulture)+" s.";}
                r.Summarize(list);
                string dir=Path.Combine(ResultsRoot,r.Id);
                using(var csv=new StreamWriter(Path.Combine(dir,"frames.csv"),false,new UTF8Encoding(false))){
                    csv.WriteLine("game_clock_ms,frame_ms,mode,threads,effects_status");
                    foreach(var f in list)csv.WriteLine(f.Time+","+f.Ms.ToString("R",CultureInfo.InvariantCulture)+","+f.Mode+","+f.Threads+","+f.EffectsStatus);
                }
                string path=Path.Combine(dir,"run.json"),temp=path+".tmp";File.WriteAllText(temp,json.Serialize(r),new UTF8Encoding(false));if(File.Exists(path))File.Delete(path);File.Move(temp,path);
            }
        }
        void RecordRun(object sender,DoWorkEventArgs e)
        {
            var q=(Request)e.Argument;var results=new List<string>();
            string series=q.Modes.Length>1?DateTime.UtcNow.ToString("yyyyMMdd-HHmmss")+"-"+Guid.NewGuid().ToString("N").Substring(0,8):null;
            var done=new List<BenchmarkRun>();
            for(int i=0;i<q.Modes.Length && !stopRequested;i++){
                var run=RecordOne(q,q.Modes[i],series,i);done.Add(run);
                if(i+1==q.Modes.Length || stopRequested || run.LauncherExitCode!=0)try{MatchSeriesLength(done);}catch{}      // (the runs stay valid, only longer, if this fails)
                results.Add((series!=null?ModePlan.Name(q.Modes[i])+": ":"")+run.Status+" · "+run.Frames.ToString("N0")+" frames"+(run.AverageFps>0?" · "+Number(run.AverageFps)+" FPS":""));
                if(run.LauncherExitCode!=0)break;                          // the next run would meet the same problem, or unrestored settings
            }
            if(series!=null && results.Count<q.Modes.Length)results.Add("Series stopped after "+results.Count+" of "+q.Modes.Length+" runs");
            e.Result=string.Join(" · ",results)+". Saved in benchmark records.";
        }
        BenchmarkRun RecordOne(Request q,string mode,string series,int index)
        {
            DateTime started=DateTime.UtcNow;
            var before=new HashSet<int>();foreach(var p in Process.GetProcessesByName(Path.GetFileNameWithoutExtension(q.Game.Def.Exe)))using(p)before.Add(p.Id);
            var run=new BenchmarkRun {Id=started.ToString("yyyyMMdd-HHmmss")+"-"+Guid.NewGuid().ToString("N").Substring(0,8),StartedUtc=started.ToString("u"),Game=q.Choice.GameName,SceneId=q.Choice.ResultSceneId,Scene=q.Choice.Name,Directory=q.Game.Dir,Manual=q.Choice.Manual,WarmupSeconds=q.Warmup,SegmentSeconds=q.Window,AutoDetect=q.Auto && q.Choice.Take==null,PanelVersion=typeof(BenchmarksView).Assembly.ManifestModule.ModuleVersionId.ToString(),Status="No frame data",Note="Captured from "+q.Warmup+" to "+(q.Warmup+q.Window)+" seconds after the first timed frame (game clock)."+" Older loaders sample detailed mode and thread count at each poll."};
            if(q.Choice.Take!=null)run.Note="Frame timing covers the recorded "+q.Choice.Name+" replay.";
            run.MaximumSceneSeconds=q.Seconds;run.LogicalProcessors=Environment.ProcessorCount;run.RequestedMode=mode;
            run.FrameRateRequest=RatePicker.Describe(q.Rate==8192?8192:q.Rate&1023);
            run.DisplayMode=q.DisplayMode??"window1080";
            run.MetroSsaa=q.MetroSsaa;
            run.BackgroundLaunch=q.BackgroundLaunch;
            if(series!=null){run.SeriesId=series;run.SeriesIndex=index;run.SeriesCount=q.Modes.Length;}
            string prefix=series!=null?"Run "+(index+1)+" of "+q.Modes.Length+" ("+ModePlan.Name(mode)+") · ":"";
            var log=new StringBuilder();var gate=new object();Process runner=null;
            string error=null;int code=-1,closedStreams=0;
            string runFolder=Path.Combine(ResultsRoot,run.Id),receipt=Path.Combine(runFolder,"cleanup.txt");
            using(var capture=new BenchmarkCapture(run) {KeepTimeline=q.Video,Auto=run.AutoDetect})
            using(var recorder=q.Video?new BenchmarkVideo(runFolder,q.VideoSound):null){
                try{
                    Directory.CreateDirectory(runFolder);
                    Installer.Inspect(q.Game);
                    DataReceivedEventHandler output=delegate(object s,DataReceivedEventArgs line){if(line.Data==null){Interlocked.Increment(ref closedStreams);return;}lock(gate){log.AppendLine(line.Data);if(log.Length>24000)log.Remove(0,12000);}};
                    string hook=ModePlan.HookMode(mode);
                    runner=LauncherOverride!=null?LauncherOverride(q.Choice.Scene,q.Game,q.Seconds,output,hook,receipt,q.MetroSsaa):SceneLauncher.Start(q.Choice.Scene,q.Game,q.Seconds,output,hook,0,null,receipt,q.DisplayMode??"window1080",q.BackgroundLaunch,q.Choice.Take==null?null:q.Choice.Take.Resource,metroSsaa:q.MetroSsaa,frameBenchmark:q.Rate);
                    DateTime nextFind=DateTime.MinValue,nextReport=DateTime.MinValue;
                    // The built-in BL2 benchmark, Arkham City and Cryostasis start in UnhobbleX. Request UnhobbleX+ once the bridge is ready.
                    int lateEnhancedGame=mode!="enhanced"?0:q.Choice.Scene.Kind=="BL2Benchmark"?GameId.Borderlands2:
                        q.Choice.Scene.Game=="ArkhamCity"?GameId.ArkhamCity:q.Choice.Scene.Game=="Cryo"?GameId.Cryostasis:0;
                    bool lateEnhanced=lateEnhancedGame!=0;
                    bool captureFailed=false,enhancedRequested=false;
                    while(!runner.HasExited){
                        if(!stopRequested && !captureFailed)try{
                            if(DateTime.UtcNow>=nextFind){
                                nextFind=DateTime.UtcNow.AddSeconds(1);
                                if(capture.Connected && !Alive(capture.Pid)){
                                    capture.Read();
                                    capture.Detach();
                                }
                                if(!capture.Connected){
                                    var block=FindBlock(q.Game,started,before);
                                    if(block!=null){
                                        capture.Attach(block);
                                        capture.LockMode();
                                        enhancedRequested=false;
                                        run.LoaderHash=LoaderHash(q.Game.Dir);
                                    }
                                }
                                if(recorder!=null)recorder.Poll(capture.Pid);
                            }
                            if(capture.Connected){capture.RecordRate(run,q.Rate);string budget=capture.LockBudget(FixedBudget,q.Choice.Scene.Game=="BL2");if(budget!=null && mode=="enhanced" && q.Choice.Scene.Game!="Cryo")run.Budget=budget;}
                            if(lateEnhanced && !enhancedRequested)enhancedRequested=capture.RequestEnhanced(lateEnhancedGame);
                            capture.Read();
                        }catch(Exception ex){captureFailed=true;error="Frame capture stopped: "+ex.Message;}
                        if(recorder!=null){if(stopRequested || captureFailed)recorder.Stop();else recorder.Check();}
                        if(DateTime.UtcNow>=nextReport){nextReport=DateTime.UtcNow.AddSeconds(1);worker.ReportProgress(0,prefix+(captureFailed?error:!capture.Connected?"Waiting for the launched game's frame counter…":capture.SegmentComplete?"Window recorded · waiting for the game to close, then restoring settings…":capture.Count==0?"Connected · waiting for frames / warm-up…":"Recording · "+capture.Count.ToString("N0")+" frames · "+(DateTime.UtcNow-started).TotalSeconds.ToString("0")+" s since launch"+(recorder!=null && recorder.Segments.Count>0?" · video":"")));}
                        Thread.Sleep(100);
                    }
                    code=runner.ExitCode;
                    if(!stopRequested && !captureFailed){capture.Read();capture.Finish();}
                    DateTime drain=DateTime.UtcNow.AddSeconds(1);
                    while(Interlocked.CompareExchange(ref closedStreams,0,0)<2 && DateTime.UtcNow<drain)Thread.Sleep(20);
                    if(q.Choice.Take!=null){
                        System.Text.RegularExpressions.Match replay;
                        bool mafia=q.Choice.Take.Kind=="mafia-street-take",metro=q.Choice.Take.Kind=="metro-fire-take";
                        string marker=@"\["+q.Choice.ReplayMarker+@"\]";
                        lock(gate)replay=System.Text.RegularExpressions.Regex.Match(log.ToString(),marker+@" (\d+) (\d+) (\d+)");
                        uint start,end;int expectedFrames;
                        if(replay.Success && uint.TryParse(replay.Groups[1].Value,out start) &&
                            uint.TryParse(replay.Groups[2].Value,out end) && end>start &&
                            int.TryParse(replay.Groups[3].Value,out expectedFrames) && expectedFrames>0)
                        {
                            capture.RestrictToReplay(start,end,expectedFrames);
                            run.ScoreRev=q.Choice.ReplayScoreRev;
                            if(!mafia && !metro){
                                capture.TrimLeadIn(start,BenchmarkChoice.TakeLeadInSeconds);
                                run.Note+="\nThe first "+BenchmarkChoice.TakeLeadInSeconds.ToString("0.#",CultureInfo.InvariantCulture)+" s of the replay (before the PhysX stage starts working) are left out.";
                            }
                        }
                        else{
                            capture.RestrictToReplay(0,0,0);
                            if(!stopRequested && error==null){
                                error="The launcher did not report a completed replay window.";
                                if(mafia){
                                    System.Text.RegularExpressions.Match failure;
                                    lock(gate)failure=System.Text.RegularExpressions.Regex.Match(log.ToString(),@"par/mafia/street: replay failed: ([^\r\n]+)");
                                    if(failure.Success)error="Distillery street replay failed. "+failure.Groups[1].Value.Trim();
                                }
                                if(metro){
                                    System.Text.RegularExpressions.Match failure;
                                    lock(gate)failure=System.Text.RegularExpressions.Regex.Match(log.ToString(),@"par/metro/take: replay failed: ([^\r\n]+)");
                                    if(failure.Success)error="Revolution fire take failed. "+failure.Groups[1].Value.Trim();
                                }
                            }
                        }
                    }
                    bool shortWindow=q.Choice.Take==null && !stopRequested && error==null && !capture.SegmentComplete && capture.Count>0;
                    if(lateEnhanced && !stopRequested && error==null && !capture.AllFramesEnhanced())
                        error="Could not verify UnhobbleX+ was active for every recorded frame.";
                    if(!stopRequested && error==null && q.Choice.Scene.Game!="Arkham"){
                        PhysMode expected=mode=="gpu"?PhysMode.Gpu:mode=="off"?PhysMode.Off:mode=="enhanced"?PhysMode.Enhanced:PhysMode.Exact;
                        if(capture.HasVerifiedModeMismatch(expected))error="The recorded PhysX mode differed from the benchmark mode.";
                    }
                    if(shortWindow){
                        // A scripted demo or built-in benchmark that runs to its end is a complete run, not a failure: a fast run can end before a long
                        // fixed window does (the Cryostasis demo's clock counts frames; Metro 2033 on the GPU, where auto-detect falls back to the fixed
                        // window). Only the launcher's sign that it finished counts: a crash, a forced close or the scene time limit still fails the run.
                        string text;lock(gate)text=log.ToString();
                        if(q.Choice.Flyby && text.Contains("Full-length flyby unavailable"))run.Note+="\nThe flyby ran at the game's own 54-second length: this copy of Mirror's Edge has a level file the full-length flyby is not made from.";
                        if(q.Choice.Scene.Game=="Cryo" && text.Contains("The demo exited (code 0)."))run.Note+="\nThe demo finished its scripted sequence before the end of the "+run.SegmentSeconds+" s window; the run covers everything up to that point.";
                        else if(BuiltInBenchmarkFinished(q.Choice.Scene.Id,text))run.Note+="\n"+BenchmarkFinishedNote(run.SegmentSeconds);
                        else if(error==null)error=ShortRunError;
                    }
                    lock(gate){var score=System.Text.RegularExpressions.Regex.Match(log.ToString(),@"\[arkham-city-result\] (min=\S+ avg=\S+ max=\S+)");if(score.Success)run.GameScore=score.Groups[1].Value;}
                    if(!File.Exists(receipt) || File.ReadAllText(receipt).Trim()!="complete")error="The scene launcher did not confirm settings restoration. Check launcher.log and the scene's recovery instructions.";
                }catch(Exception ex){error=ex.Message;}
                finally{if(runner!=null)runner.Dispose();if(recorder!=null)recorder.FinishSegments();}
                run.LauncherExitCode=code;run.StoppedEarly=stopRequested;run.ElapsedSeconds=(DateTime.UtcNow-started).TotalSeconds;
                if(run.PhysXProcessor=="GPU" || run.PhysXProcessor=="CPU and GPU")try{run.GpuName=Installer.PhysXGpuName();}catch{}
                string mismatch=run.ProcessorMismatch();if(mismatch!=null && error==null)error=mismatch;
                run.Status=error!=null||code!=0?"Failed / partial":stopRequested?"Stopped early":run.LostFrames>0||run.Restarts>0||run.InvalidFrames>0?"Incomplete data":capture.Count==0?"No frame data":"Recorded";
                if(capture.Count==0 && (q.Choice.Take==null || error==null))run.Note+="\nNo valid frames were received after warm-up. Check that UnhobbleX is installed in this game and its Present hook is supported.";
                if(error!=null)run.Note+="\n"+error;if(code!=0)run.Note+="\nScene launcher failed; check launcher.log and the scene's restoration instructions.";
                if(run.Manual)run.Note+="\nManual gameplay: scene timing and player actions are not controlled.";
                if(recorder!=null){run.Video=recorder.Segments.Count>0;if(recorder.Note!=null)run.Note+="\n"+recorder.Note;if(run.Video && recorder.AudioNote!=null)run.Note+="\n"+recorder.AudioNote;else if(!run.Video)run.Note+="\nVideo was not recorded: no game window was found.";}
                activeFolder=runFolder;capture.Save(activeFolder);
                if(recorder!=null){recorder.BenchStart=run.Detected?run.BenchStartUnixMs:0;recorder.BenchEnd=run.Detected?run.BenchEndUnixMs:0;recorder.Save();}
                lock(gate)File.WriteAllText(Path.Combine(activeFolder,"launcher.log"),log.ToString(),new UTF8Encoding(false));
            }
            return run;
        }
        const string ShortRunError="The game did not reach the end of the capture window.";
        static string BenchmarkFinishedNote(int window){return "The game's own benchmark finished before the end of the "+window+" s window; the run covers everything up to that point.";}
        // The launchers' signs that a game's built-in benchmark ran to its end: Metro's benchmark tool saved a result without the scene time
        // limit closing the game, the Mirror's Edge flyby and the Borderlands 2 benchmark closed the game cleanly by themselves, and Arkham
        // City's end screen was read. Each message comes from one launcher only. The other built-in benchmarks give no such sign.
        internal static bool BuiltInBenchmarkFinished(string sceneId,string log)
        {
            if(sceneId!="benchmark" || string.IsNullOrEmpty(log))return false;
            return log.Contains("Benchmark results: ") && !log.Contains("Time limit reached; closing the game.")
                || log.Contains("Mirror's Edge flyby exited (code 0).")
                || log.Contains("The built-in Benchmark map loaded and the game shut down cleanly.")
                || log.Contains("[arkham-city-result] ");
        }
        // Runs saved before a finished built-in benchmark counted as complete: when ending before the window was the run's only problem and
        // its launcher log shows the benchmark finished, it is shown as the complete run it is. The saved file is left as it was.
        internal static void Reclassify(string folder,BenchmarkRun run)
        {
            if(run.Status!="Failed / partial" || run.StoppedEarly || run.LauncherExitCode!=0 || run.SceneId!="benchmark" || run.Note==null || !run.Note.Contains("\n"+ShortRunError))return;
            string text;try{var info=new FileInfo(Path.Combine(folder,"launcher.log"));if(!info.Exists || info.Length>1024*1024)return;text=File.ReadAllText(info.FullName);}catch(Exception){return;}
            if(!BuiltInBenchmarkFinished(run.SceneId,text))return;
            run.Note=run.Note.Replace("\n"+ShortRunError,"\n"+BenchmarkFinishedNote(run.SegmentSeconds));
            run.Status=run.LostFrames>0||run.Restarts>0||run.InvalidFrames>0?"Incomplete data":run.Frames==0?"No frame data":"Recorded";
        }
        static List<KeyValuePair<string,BenchmarkRun>> ReadHistory()
        {
            var list=new List<KeyValuePair<string,BenchmarkRun>>();if(!Directory.Exists(ResultsRoot))return list;
            var serializer=new JavaScriptSerializer {MaxJsonLength=8*1024*1024};
            foreach(var file in Directory.GetFiles(ResultsRoot,"run.json",SearchOption.AllDirectories).OrderByDescending(p=>p).Take(300))try{if(new FileInfo(file).Length>8*1024*1024)continue;var run=serializer.Deserialize<BenchmarkRun>(File.ReadAllText(file));if(run!=null && run.Schema==1 && !string.IsNullOrWhiteSpace(run.Id) && !string.IsNullOrWhiteSpace(run.Game) && !string.IsNullOrWhiteSpace(run.Scene) && run.Frames>=0 && run.Chart!=null && run.Chart.Length<=500 && run.Chart.All(v=>!float.IsNaN(v) && !float.IsInfinity(v) && v>=0)){Reclassify(Path.GetDirectoryName(file),run);list.Add(new KeyValuePair<string,BenchmarkRun>(Path.GetDirectoryName(file),run));}}catch{}
            return list;
        }
        void UpdateDeleteButtons(){bool idle=!IsBusy;deleteRun.Enabled=idle && history.SelectedItems.Count>0;deleteAll.Enabled=idle && history.Items.Count>0;}
        // Only folders inside the benchmark history folder are ever deleted.
        static bool InResults(string folder){try{string root=Path.GetFullPath(ResultsRoot).TrimEnd('\\')+"\\";return Path.GetFullPath(folder).StartsWith(root,StringComparison.OrdinalIgnoreCase);}catch(Exception){return false;}}
        void DeleteRuns(bool all)
        {
            if(IsBusy)return;
            var folders=new List<string>();
            if(all){if(Directory.Exists(ResultsRoot))foreach(var file in Directory.GetFiles(ResultsRoot,"run.json",SearchOption.AllDirectories))folders.Add(Path.GetDirectoryName(file));}
            else if(history.SelectedItems.Count>0)folders.Add(SelectedRunFolder());
            folders=folders.Where(InResults).Distinct().ToList();if(folders.Count==0)return;
            string ask=all?"Delete all "+folders.Count+" saved benchmark runs, with their frame data and any recorded video? This cannot be undone.":"Delete the saved run \""+history.SelectedItems[0].SubItems[0].Text+" · "+history.SelectedItems[0].SubItems[1].Text+"\", with its frame data and any recorded video? This cannot be undone.";
            if(MessageBox.Show(this,ask,"Delete benchmark runs",MessageBoxButtons.YesNo,MessageBoxIcon.Warning,MessageBoxDefaultButton.Button2)!=DialogResult.Yes)return;
            var gone=new HashSet<string>(StringComparer.OrdinalIgnoreCase);string failure=null;
            foreach(var folder in folders)try{Directory.Delete(folder,true);gone.Add(folder);}catch(Exception ex){failure=ex.Message;}
            history.BeginUpdate();try{foreach(ListViewItem item in history.Items.Cast<ListViewItem>().ToList())if(gone.Contains(((KeyValuePair<string,BenchmarkRun>)item.Tag).Key))history.Items.Remove(item);
                if(history.Items.Count>0 && history.SelectedItems.Count==0)history.Items[0].Selected=true;}finally{history.EndUpdate();}
            state.Text=(gone.Count==1?"Deleted 1 run.":"Deleted "+gone.Count+" runs.")+(failure!=null?" Some could not be deleted: "+failure:"");
            UpdateDeleteButtons();ReviewSelection();LoadHistory();
        }
        string SelectedRunFolder(){return history.SelectedItems.Count>0?((KeyValuePair<string,BenchmarkRun>)history.SelectedItems[0].Tag).Key:activeFolder??ResultsRoot;}
        void RequestReview()
        {
            // ListView can raise selection changes while creating its native handle.
            // Defer layout until that event returns to avoid reentering handle creation.
            if(closing || Disposing || IsDisposed || !IsHandleCreated || reviewPending)return;
            reviewPending=true;
            BeginInvoke((MethodInvoker)delegate {reviewPending=false;ReviewSelection();});
        }
        internal static bool SameWindow(BenchmarkRun a, BenchmarkRun b)
        {
            if(a.Detected!=b.Detected || a.ScoreRev!=b.ScoreRev || a.WarmupSeconds!=b.WarmupSeconds ||
               a.SegmentSeconds!=b.SegmentSeconds || a.Game!=b.Game || a.SceneId!=b.SceneId)return false;
            if(a.StoppedEarly || b.StoppedEarly || a.Frames<=0 || b.Frames<=0 ||
               a.Status!="Recorded" || b.Status!="Recorded")return false;
            // Accept at most the boundary frame at either end of the cut.
            return Math.Abs(a.Seconds-b.Seconds)*1000 <= Math.Max(1,a.WorstMs+b.WorstMs);
        }

        // The selected run's series side by side, in recording order: "Series: Original PhysX 76.0 / 13.0 · ... (average / 1% low FPS)".  Null outside a series.
        string SeriesComparison(BenchmarkRun run)
        {
            if(run.SeriesId==null)return null;
            var parts=new SortedDictionary<int,string>();
            foreach(ListViewItem item in history.Items){
                var other=((KeyValuePair<string,BenchmarkRun>)item.Tag).Value;
                if(other.SeriesId!=run.SeriesId || parts.ContainsKey(other.SeriesIndex))continue;
                if(!SameWindow(run,other))
                    return "Series comparison unavailable. The runs used different recording windows or a run was incomplete.";
                parts[other.SeriesIndex]=ModePlan.Name(other.RequestedMode)+" "+(other.Frames>0?Number(other.AverageFps)+" / "+Number(other.Low1Fps):"no data")+(other.Status=="Recorded"?"":" ("+other.Status.ToLowerInvariant()+")");
            }
            return parts.Count<2?null:"Series: "+string.Join(" · ",parts.Values)+"  (average / 1% low FPS)";
        }
        // Peak smoothed FPS over all saved runs of the same game and scene scored the same way (the recorded pool), used as the chart's shared scale.
        float ScenePeak(BenchmarkRun run)
        {
            float peak=0;
            foreach(ListViewItem item in history.Items){
                var other=((KeyValuePair<string,BenchmarkRun>)item.Tag).Value;
                if(other.Game!=run.Game||other.Scene!=run.Scene||other.ScoreRev!=run.ScoreRev||other.Chart==null||other.Chart.Length==0)continue;
                foreach(var v in BenchmarkChart.Smoothed(other.Chart))if(v>peak)peak=v;
            }
            return peak;
        }
        const int StatusColumn=4;
        static bool ProblemRun(ListViewItem item){return item!=null && item.Tag is KeyValuePair<string,BenchmarkRun> && RunExplanation.HasProblem(((KeyValuePair<string,BenchmarkRun>)item.Tag).Value);}
        // The round [?] at the right end of a Status cell, and the slightly larger area that answers a click.
        Rectangle HelpGlyph(Rectangle cell){int d=Math.Max(9,Math.Min(cell.Height-4,P(15)));return new Rectangle(cell.Right-P(6)-d,cell.Top+(cell.Height-d)/2,d,d);}
        Rectangle HelpTarget(Rectangle cell){var g=HelpGlyph(cell);g.Inflate(P(4),P(3));return g;}
        void DrawHistoryCell(object sender,DrawListViewSubItemEventArgs e)
        {
            if(e.ColumnIndex!=StatusColumn || !ProblemRun(e.Item)){e.DrawDefault=true;return;}
            bool selected=e.Item.Selected,focused=history.Focused;
            // The same colours as the list's own rows: highlight while it has focus, grey when it does not (HideSelection is off).
            Color back=selected?(focused?SystemColors.Highlight:SystemColors.Control):history.BackColor,fore=selected && focused?SystemColors.HighlightText:history.ForeColor;
            var cell=e.Bounds;using(var brush=new SolidBrush(back))e.Graphics.FillRectangle(brush,cell);
            var glyph=HelpGlyph(cell);
            var text=new Rectangle(cell.Left+P(6),cell.Top,Math.Max(0,glyph.Left-P(4)-cell.Left-P(6)),cell.Height);
            TextRenderer.DrawText(e.Graphics,e.SubItem.Text,history.Font,text,fore,TextFormatFlags.Left|TextFormatFlags.VerticalCenter|TextFormatFlags.SingleLine|TextFormatFlags.EndEllipsis|TextFormatFlags.NoPrefix|TextFormatFlags.NoPadding);
            Color mark=selected && focused?SystemColors.HighlightText:Color.FromArgb(40,100,180);
            var smooth=e.Graphics.SmoothingMode;e.Graphics.SmoothingMode=System.Drawing.Drawing2D.SmoothingMode.AntiAlias;
            using(var pen=new Pen(mark,Math.Max(1f,scale)))e.Graphics.DrawEllipse(pen,glyph.X,glyph.Y,glyph.Width-1,glyph.Height-1);
            e.Graphics.SmoothingMode=smooth;
            using(var font=new Font(history.Font.FontFamily,Math.Max(6f,history.Font.Size*0.82f),FontStyle.Bold))
                TextRenderer.DrawText(e.Graphics,"?",font,glyph,mark,TextFormatFlags.HorizontalCenter|TextFormatFlags.VerticalCenter|TextFormatFlags.SingleLine|TextFormatFlags.NoPadding);
        }
        void ExplainRun(ListViewItem item)
        {
            var pair=(KeyValuePair<string,BenchmarkRun>)item.Tag;
            RunExplanation explanation;
            try{explanation=RunExplanation.For(pair.Value,pair.Key);}catch(Exception ex){state.Text="Could not explain this run: "+ex.Message;return;}
            RunExplanationDialog.Show(FindForm(),explanation,pair.Key);
        }
        void ReviewSelection()
        {
            if(closing || IsDisposed || Disposing)return;
            if(history.SelectedItems.Count==0){review.Text="No run selected. Launch a benchmark above to save your first record.";chart.Values=new float[0];chart.Run=null;chart.Frames=null;chartFolder=null;chart.Seconds=0;chart.ScenePeak=0;}
            else{var r=((KeyValuePair<string,BenchmarkRun>)history.SelectedItems[0].Tag).Value;review.Text=r.Game+" · "+r.Scene+"\n"+r.Status+" · "+r.Frames.ToString("N0")+" frames · "+r.Seconds.ToString("0.0")+" s of captured frame time · modes: "+r.Modes+" · threads: "+r.ThreadCounts+"\nAverage "+Number(r.AverageFps)+" FPS · 1% low "+Number(r.Low1Fps)+" FPS · worst "+r.WorstMs.ToString("0.0")+" ms · skipped "+r.LostFrames+", invalid "+r.InvalidFrames+"\n"+r.Note;chart.Values=r.Chart??new float[0];chart.Run=r;chart.Seconds=r.Seconds;chart.ScenePeak=ScenePeak(r);
                // The other chart views use every frame; read them once per selected run.
                string runFolder=((KeyValuePair<string,BenchmarkRun>)history.SelectedItems[0].Tag).Key;if(runFolder!=chartFolder){chartFolder=runFolder;chart.Frames=BenchmarkChart.ReadFrames(runFolder);}}
            if(history.SelectedItems.Count>0){var selected=((KeyValuePair<string,BenchmarkRun>)history.SelectedItems[0].Tag).Value;if(!string.IsNullOrEmpty(selected.DisplayMode))review.Text+="\nDisplay: "+SceneLauncher.DisplayName(selected.DisplayMode);
                if(selected.MetroSsaa!=null)review.Text+=" · SSAA: "+selected.SsaaSummary();
                if(selected.GameScore!=null)review.Text+="\nGame's own benchmark result (FPS): "+selected.GameScore;
                if(selected.PhysXProcessor!=null)review.Text+="\nPhysX processor: "+selected.PhysXProcessor+(selected.GpuName!=null?" ("+selected.GpuName+")":"");
                string compared=SeriesComparison(selected);if(compared!=null)review.Text+="\n"+compared;}
            chart.Invalidate();LayoutPage();
        }
        int P(int n){return (int)Math.Round(n*scale);}
        public void SetInteractiveResize(bool active) { resizeLayout.SetInteractive(active); }
        void Place(Control c,int x,int y,int w,int h)
        {
            var bounds=new Rectangle(P(x),P(y),P(Math.Max(1,w)),P(h));
            if(layoutBounds!=null)layoutBounds.Set(c,bounds);
            else if(c.Bounds!=bounds)c.Bounds=bounds;
        }
        static void FitDropDown(object sender,EventArgs e)
        {
            var box=(ComboBox)sender;int w=box.Width;
            foreach(var item in box.Items)w=Math.Max(w,TextRenderer.MeasureText(box.GetItemText(item),box.Font).Width+SystemInformation.VerticalScrollBarWidth+8);
            box.DropDownWidth=Math.Min(w,Screen.FromControl(box).WorkingArea.Width);
        }
        int TextHeight(Label l,int w){return (int)Math.Ceiling(TextRenderer.MeasureText(l.Text,l.Font,new Size(P(Math.Max(10,w-8)),int.MaxValue),TextFormatFlags.WordBreak | TextFormatFlags.NoPrefix).Height/scale)+16;}
        void LayoutPage()
        {
            if(layingOut || closing || IsDisposed || Disposing)return;
            if(content==null || choices==null)return;
            layingOut=true;layoutBounds=new ControlBoundsBatch();SuspendLayout();content.SuspendLayout();Size used=ClientSize;
            try{
                // A window taller than the page gives its spare height first to the benchmark list, until every benchmark shows (in the wide layout,
                // also whatever the settings column leaves free beside it), then to the saved runs and the chart. Each pass places every control again.
                // The page never needs a horizontal scroll bar: one left over from a wider layout (while the window narrows) does not count.
                int viewH=(int)Math.Floor((ClientSize.Height+(HorizontalScroll.Visible?SystemInformation.HorizontalScrollBarHeight:0))/scale)-2,choiceRoom,slack,hw;
                int y=Arrange(0,0,out choiceRoom,out slack,out hw),spare=viewH-y,choiceExtra=0;
                if(spare>0 && choiceRoom>0){choiceExtra=Math.Min(choiceRoom,slack+spare/2);y=Arrange(choiceExtra,0,out choiceRoom,out slack,out hw);spare=viewH-y;}
                if(spare>0)y=Arrange(choiceExtra,spare,out choiceRoom,out slack,out hw);
                int w=Math.Max(270,(int)(PanelLayout.ContentWidth(this)/scale)-24);
                // A focused picker can scroll the old, wider content sideways while shrinking.
                // Preserve the scroll origin until WinForms recomputes the new viewport.
                layoutBounds.Set(content,AutoScrollPosition.X,AutoScrollPosition.Y,P(w+24),P(y));layoutBounds.Apply();
                if(AutoScrollMinSize.Height!=P(y))AutoScrollMinSize=new Size(0,P(y));
                StretchSceneColumn(P(hw));
            }finally{layoutBounds=null;content.ResumeLayout(false);ResumeLayout(false);PerformLayout();layingOut=false;}
            // A scroll bar that came or went during the layout resized the page, and that resize was ignored while laying out: lay out again.
            if(ClientSize!=used && !closing)resizeLayout.Request();
        }
        // The Game / scene column takes the saved-runs list's spare width, until the user drags it to a width of their own.
        int autoSceneWidth;
        void StretchSceneColumn(int listWidth)
        {
            if(history.Columns.Count<2)return;
            var scene=history.Columns[1];if(autoSceneWidth!=0 && scene.Width!=autoSceneWidth)return;
            int others=0;for(int i=0;i<history.Columns.Count;i++)if(i!=1)others+=history.Columns[i].Width;
            int want=Math.Max(205,listWidth-SystemInformation.VerticalScrollBarWidth-SystemInformation.Border3DSize.Width*2-others);
            if(scene.Width!=want)scene.Width=want;autoSceneWidth=want;
        }
        // Places every control, with the benchmark list and the saved runs (and chart) taller by the given amounts, and returns the page height.
        // choiceRoom: how much taller the benchmark list can get before every benchmark shows; slack: how far the settings column reaches below the
        // benchmark list's column in the wide layout; savedWidth: the saved-runs list's width.
        int Arrange(int choiceExtra,int savedExtra,out int choiceRoom,out int slack,out int savedWidth)
        {
            int w=Math.Max(270,(int)(PanelLayout.ContentWidth(this)/scale)-24),x=12,y=12;bool wide=w>=720;
            int chipW=gpuChip.Visible?(int)Math.Ceiling(gpuChip.Measure()/scale):0;
            Place(title,x,y,w-(chipW>0?chipW+8:0),30);if(chipW>0)Place(gpuChip,x+w-chipW,y+2,chipW,26);y+=34;int ih=TextHeight(intro,w);Place(intro,x,y,w,ih);y+=ih+8;
            // The benchmark list grows by whole rows, so it never shows half a row at the bottom.
            float row=Math.Max(1,choices.ItemHeight/scale);int grow=(int)(Math.Floor(Math.Max(0,choiceExtra)/row)*row);
            int full=Math.Max(60,(int)Math.Ceiling(choices.Items.Count*choices.ItemHeight/scale)+8),ch=Math.Min(full,Math.Min(184,full)+grow);choiceRoom=full-ch;
            int listW=wide?(w-16)/2:w;Place(choices,x,y,listW,ch);
            int sx=wide?x+listW+16:x,sy=wide?y:y+ch+10,sw=wide?w-listW-16:w;
            int dh,leftEnd=y+ch;
            // Wide: the description sits under the list so both columns fill evenly; narrow: it follows the list.
            if(wide){dh=TextHeight(description,listW);Place(description,x,y+ch+8,listW,dh);leftEnd=y+ch+8+dh;}
            else{dh=TextHeight(description,sw);Place(description,sx,sy,sw,dh);sy+=dh+8;}
            bool flyby=Selected!=null && Selected.Flyby;
            if(!flyby){
                if(sw<360){int th=TextHeight(durationLabel,sw);Place(durationLabel,sx,sy,sw,th);sy+=th;Place(duration,sx,sy,80,24);sy+=30;th=TextHeight(warmupLabel,sw);Place(warmupLabel,sx,sy,sw,th);sy+=th;Place(warmup,sx,sy,80,24);sy+=30;}
                else{Place(durationLabel,sx,sy,sw-86,24);Place(duration,sx+sw-80,sy,80,24);sy+=30;Place(warmupLabel,sx,sy,sw-86,24);Place(warmup,sx+sw-80,sy,80,24);sy+=30;}
            }
            if(sw<360){Place(modeLabel,sx,sy,sw,22);sy+=22;Place(modePicker,sx,sy,sw,24);sy+=30;}
            else{int mw=Math.Min(360,sw-90);Place(modeLabel,sx,sy,sw-mw-6,24);Place(modePicker,sx+sw-mw,sy,mw,24);sy+=30;}
            Place(frameRateLabel,sx,sy,sw,22);sy+=24;
            Place(frameRate,sx,sy,sw,28);sy+=34;
            Place(displayLabel,sx,sy,sw,22);sy+=24;Place(displayPicker,sx,sy,sw,28);sy+=36;
            if(Selected!=null && SceneLauncher.SupportsMetroSsaa(Selected.Scene)){
                Place(metroSsaaLabel,sx,sy+4,56,22);Place(metroSsaaPicker,sx+58,sy,112,28);sy+=34;
            }
            Place(backgroundLaunch,sx,sy,sw,26);sy+=32;
            if(!flyby){int ah=Math.Max(24,(int)Math.Ceiling(TextRenderer.MeasureText(autoDetect.Text,autoDetect.Font,new Size(P(Math.Max(10,sw-28)),int.MaxValue),TextFormatFlags.WordBreak).Height/scale)+6);Place(autoDetect,sx,sy,sw,ah);sy+=ah+2;}
            int vh=Math.Max(24,(int)Math.Ceiling(TextRenderer.MeasureText(video.Text,video.Font,new Size(P(Math.Max(10,sw-28)),int.MaxValue),TextFormatFlags.WordBreak).Height/scale)+6);Place(video,sx,sy,sw,vh);sy+=vh+2;Place(videoSound,sx+20,sy,sw-20,24);sy+=30;
            if(setupNeeded){int nh=SetupNotice.Height(setupNote,sw,scale);Place(setupNote,sx,sy,sw,nh);sy+=nh+6;}
            Place(launch,sx,sy,sw,32);sy+=38;Place(stop,sx,sy,Math.Min(140,sw-100),28);Place(refresh,sx+sw-90,sy,90,28);sy+=36;
            slack=wide?Math.Max(0,sy-leftEnd):0;
            y=Math.Max(leftEnd,sy)+10;Place(state,x,y,w,TextHeight(state,w));y+=TextHeight(state,w)+12;
            bool side=w>=900;int hw=side?(int)(w*0.58):w;savedWidth=hw;
            // Side by side, the chart is as tall as the saved runs; stacked, the two share the extra height.
            int extra=Math.Max(0,savedExtra),listExtra=side?extra:extra/2;
            Place(savedTitle,x,y,Math.Max(80,hw-378),25);Place(deleteRun,x+hw-370,y-2,98,28);Place(deleteAll,x+hw-264,y-2,98,28);Place(folder,x+hw-154,y-2,154,28);int top=y;y+=34;Place(history,x,y,hw,170+listExtra);y+=180+listExtra;
            int rh=TextHeight(review,hw);Place(review,x,y,hw,rh);y+=rh+8;
            // Wide: the chart sits beside the saved runs and review text so everything fits on one screen.
            if(side){int cx=x+hw+16;Place(chart,cx,top,w-hw-16,204+listExtra);y+=4;}   // top to bottom of the saved-runs list, not the full left column
            else{Place(chart,x,y,w,186+extra-listExtra);y+=198+extra-listExtra;}
            return y;
        }
        protected override void Dispose(bool disposing)
        {
            if(disposing){
                closing=true;
                // Removing children must not run the scrolling layout and create
                // handles for controls that are themselves being torn down.
                SuspendLayout();content.SuspendLayout();
                resizeLayout.Dispose();discovery.Dispose();historyWorker.Dispose();worker.Dispose();tips.Dispose();
            }
            base.Dispose(disposing);
        }
    }
}
