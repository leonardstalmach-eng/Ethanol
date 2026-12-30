import AVFoundation

// Plays the songs of the menu's emotes (ethanol/menu/music) when the plugin in the game asks for them.

/// The music to a dance. While somebody dances, the game says four times a second which song, how loud, where in it and how
/// fast: "sunvisor 0.70 3.250 1.00". This follows that, and falls silent when the lines stop, as when the game is paused.
final class Music {
    private let engine = AVAudioEngine(), player = AVAudioPlayerNode(), speed = AVAudioUnitVarispeed()
    private var song = "", buffer: AVAudioPCMBuffer?
    private var begun = 0.0                       // where in the song the player was started
    private var loud: Float = 0, want: Float = 0  // now, and where it is going
    private var last = Date.distantPast
    private var timer: Timer?
    private let folder: URL?
    /// Turns everything down, for checks nobody should hear.
    var quiet = false { didSet { engine.mainMixerNode.outputVolume = quiet ? 0 : 0.84 } }

    init(folder: URL? = Bundle.main.resourceURL?.appendingPathComponent("Music")) {
        self.folder = folder
        engine.attach(player)
        engine.attach(speed)
        engine.mainMixerNode.outputVolume = 0.84  // the loudest song peaks at 1.18
        // Another headset or speaker: the engine stops itself, and the next line starts it on the new one.
        NotificationCenter.default.addObserver(forName: .AVAudioEngineConfigurationChange, object: engine, queue: .main) { [weak self] _ in self?.halt() }
    }

    func heard(_ line: String) {
        let w = line.split(separator: " ")
        guard w.count == 4, let v = Float(w[1]), let at = Double(w[2]), let r = Float(w[3]) else { want = 0; return }
        last = Date()
        want = min(1, max(0, v))
        let name = String(w[0])
        if name != song || !player.isPlaying || !engine.isRunning { return begin(name, at, r) }
        guard let now = place, let len = length else { return }
        var off = (at - now).truncatingRemainder(dividingBy: len)
        if off > len / 2 { off -= len } else if off < -len / 2 { off += len }
        if abs(off) > 0.14 { begin(name, at, r) }
        else {  // a little drift: catch up unheard
            var pull: Double = 0
            if abs(off) > 0.025 { pull = min(0.01, max(-0.01, off * 0.15)) }
            speed.rate = max(Float(0.25), r) * Float(1 + pull)
        }
    }
    var playing: Bool { player.isPlaying && engine.isRunning }
    var length: Double? { buffer.map { Double($0.frameLength) / $0.format.sampleRate } }
    /// Seconds into the song.
    var place: Double? {
        guard let len = length, let t = player.lastRenderTime, t.isSampleTimeValid, let p = player.playerTime(forNodeTime: t) else { return nil }
        return (begun + Double(p.sampleTime) / p.sampleRate).truncatingRemainder(dividingBy: len)
    }

    private func begin(_ name: String, _ at: Double, _ rate: Float) {
        if name != song || buffer == nil {
            guard let u = folder?.appendingPathComponent(name + ".m4a"), let f = try? AVAudioFile(forReading: u),
                  let b = AVAudioPCMBuffer(pcmFormat: f.processingFormat, frameCapacity: AVAudioFrameCount(f.length)), (try? f.read(into: b)) != nil, b.frameLength > 1000 else { return halt() }
            halt()
            engine.connect(player, to: speed, format: b.format)
            engine.connect(speed, to: engine.mainMixerNode, format: b.format)
            buffer = b
            song = name
        }
        guard let b = buffer, let len = length, let part = AVAudioPCMBuffer(pcmFormat: b.format, frameCapacity: b.frameLength) else { return }
        player.stop()
        if !engine.isRunning { loud = 0; guard (try? engine.start()) != nil else { return } }
        speed.rate = max(0.25, rate)
        begun = at.truncatingRemainder(dividingBy: len)
        // The rest of this round first, then whole rounds without a seam.
        let from = min(Int(begun * b.format.sampleRate), Int(b.frameLength) - 1), n = Int(b.frameLength) - from
        for c in 0..<Int(b.format.channelCount) { if let s = b.floatChannelData?[c], let d = part.floatChannelData?[c] { d.update(from: s + from, count: n) } }
        part.frameLength = AVAudioFrameCount(n)
        player.volume = loud
        player.scheduleBuffer(part)
        player.scheduleBuffer(b, at: nil, options: .loops)
        player.play()
        guard timer == nil else { return }
        let t = Timer(timeInterval: 0.03, repeats: true) { [weak self] _ in self?.tick() }
        RunLoop.main.add(t, forMode: .common)
        timer = t
    }
    private func tick() {
        if Date().timeIntervalSince(last) > 1.2 { want = 0 }
        loud += min(0.09, max(-0.09, want - loud))
        player.volume = loud
        if want == 0, loud == 0 { halt() }
    }
    func halt() {
        timer?.invalidate(); timer = nil
        player.stop()
        engine.stop()
        loud = 0
    }
}
