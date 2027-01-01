// Exercise the panel's frame reader with a synthetic loader block, without launching a game.
using System;
using System.Diagnostics;
using System.IO.MemoryMappedFiles;
using UnhobbleX;

static class BenchmarkCaptureTest
{
    const int Fps = 200;

    static void Present(MemoryMappedViewAccessor view, int count)
    {
        int first = view.ReadInt32(Off.FramesTotal);
        for (int i = first; i < first + count; i++)
        {
            int slot = Off.Frames + (i % Off.FramesN) * 12;
            view.Write(slot, 1000f / Fps);
            view.Write(slot + 4, 1000 + i * (1000 / Fps));
        }
        view.Write(Off.FramesTotal, first + count);
    }

    static void Flyby(bool missPolls)
    {
        int pid = Process.GetCurrentProcess().Id;
        var run = new BenchmarkRun { WarmupSeconds = BenchmarkChoice.FlybyWarmup, SegmentSeconds = BenchmarkChoice.FlybyWindow };
        using (var map = MemoryMappedFile.CreateNew("PhysXParCtl_" + pid, Off.Size))
        using (var view = map.CreateViewAccessor())
        using (var capture = new BenchmarkCapture(run))
        {
            view.Write(Off.Magic, Off.MagicValue);
            view.Write(Off.Version, 4);
            capture.Attach(Block.TryOpen(pid, "Flyby"));

            // Poll every 100 ms. In the second run, let the ring overwrite one scored frame.
            int gapAt = (run.WarmupSeconds + 1) * Fps;
            int end = (run.WarmupSeconds + run.SegmentSeconds) * Fps;
            for (int frame = 0; frame <= end; )
            {
                int count = missPolls && frame == gapAt ? Off.FramesN + 1 : Fps / 10;
                Present(view, count);
                capture.Read();
                frame += count;
            }

            int lost = missPolls ? 1 : 0;
            int expected = run.SegmentSeconds * Fps - lost;
            if (!capture.SegmentComplete || capture.Count != expected || run.LostFrames != lost)
                throw new Exception("Unexpected frame count at the end of the flyby window.");

            // The game keeps presenting for another 17 seconds before the final read.
            Present(view, 17 * Fps);
            capture.Read();
            if (capture.Count != expected) throw new Exception("Shutdown changed the scored frame count.");
            if (run.LostFrames != lost)
                throw new Exception("Expected " + lost + " lost frames after shutdown, got " + run.LostFrames + ".");
        }
    }

    static void Main()
    {
        Flyby(false);
        Flyby(true);
        Console.WriteLine("Flyby frame capture checks passed.");
    }
}
