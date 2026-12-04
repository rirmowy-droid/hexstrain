package audio.hexstrain

/** The C++ engine (app/src/main/cpp): Oboe output, the sequencer, drums and the layered bass. */
object NativeAudio {
    init { System.loadLibrary("hexstrain") }

    /** Opens the output and builds a fresh engine; returns the sample rate (0 if no output could be opened). */
    @JvmStatic external fun init(eco: Int): Int
    @JvmStatic external fun start(): Boolean
    @JvmStatic external fun stop()
    @JvmStatic external fun shutdown()
    /** Engine commands, one per line: "STATE {json}", "PLAY", "STOP". */
    @JvmStatic external fun post(cmds: String)
    /** step, chord, playing, load %, peak load %, xruns, sample rate, buffer frames */
    @JvmStatic external fun status(): IntArray
    /** last 1024 output frames, interleaved L/R */
    @JvmStatic external fun scope(out: FloatArray)
}
