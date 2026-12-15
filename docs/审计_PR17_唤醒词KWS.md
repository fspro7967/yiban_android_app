<!-- 作用：PR #17（AG2 · 唤醒词 KWS 引擎 + 麦克风采集）的代码审计：做了什么、问题、修改建议、合并条件 -->
# PR #17 代码审计：唤醒词 KWS 引擎 + 麦克风采集（AG2）

| 项 | 内容 |
|---|---|
| PR | #17 `feat(voice): 唤醒词 S4 —— KWS 引擎 + 麦克风采集（AG2，基于最新 main）` |
| 分支 / 头 | `feat/ag2-kws` @ `662a842`（2 个提交：`c429d20` 首版、`662a842` 对照 c-api.h 修三处），基于 main `22c9b68` |
| 作者 | AG2 · Lin Xianhai |
| 审计日期 | 2026-12-14 |
| 审计方式 | 5 个维度并行审查（sherpa C API 对接、JNI 与并发生命周期、Java 采集、与现有架构集成、文档准确性），每个维度的发现都由一个独立核实者逐条复核、尝试反驳，最后再跑一轮查漏。原始发现 50 条，去重后合并成下面的 21 条。审计时没有改动任何代码，本报告随审计结论一起提交到 PR 分支，供作者对照修改。 |

---

## 0. 结论先说

- **编译层面基本没问题**。作者说“没编译过”，审计时用本机 NDK 27 clang 加 Qt 6.11.1 `android_arm64_v8a` 头文件，对 PR 版 `kws_engine.cpp` 做了 `-fsyntax-only -Wall -Wextra`，零报错零警告。`AudioCapture.java` 用 `javac -Xlint:all` 检查，零告警。`third_party/sherpa-onnx/jniLibs/arm64-v8a/libsherpa-onnx-c-api.so` 导出了全部 12 个 Keyword 相关符号。剩下没验证的只有链接、打包和真机运行。
- **合入后不会影响现有功能**。`createVoiceEngine()` 仍返回 `NullEngine`，也没有任何代码调用 `AudioCapture.start/stop`，所以这批代码合入后**不会被执行**。桌面构建和单测也不受影响：`SPEECH_SOURCES` 只在 Android 下设置，`tests/` 不编译它们。
- **问题集中在两处**：一是“接上线以后”会暴露的运行时缺陷，二是设计文档里与事实不符的说法。下面 4 条最重要：
  1. **喊“救命”进不了 SOS**（P0-1）。所有关键词都发 `wakeWordDetected`，PR 文档却把“喊救命直接进 SOS”写成了验收项。另外，修好路由之后，0.10 的松阈值加上 SOS 不做二次确认，会导致电视声音误拨家人电话。
  2. **析构和采集线程之间有 use-after-free**（P0-2）。`g_current` 是裸全局指针，`g_feedMutex` 保护不到对象的生命周期。
  3. **`AudioCapture` 的 stop/start 存在竞态，异常也没有兜底**（P0-3）。`join(500)` 和阻塞 0.5 秒的 `read` 差不多长，超时之后新旧会话会串线；采集线程里没有任何 try/catch，和文件头注释“异常一律降级”的说法不符。
  4. **模型文件名和官方包对不上**（P0-4）。照文档把模型放进 assets，`init` 必定失败，而且失败时没有任何提示。
- **合并建议：要求修改后再合（Request changes）**。上面 4 条的修改量都不大，适合在本 PR 内改完，同时把设计文档里与事实不符的地方改掉（见 §4）。至于“接线”（工厂、开麦、整句识别、前台服务、隐私开关），PR 已经声明留到后续，可以放到下一个 PR，按 §3 的清单逐项完成。

---

## 1. 这个 PR 做了什么

| 文件 | 内容 |
|---|---|
| `src/voice/kws_engine.{h,cpp}`（新增，239 行） | `KwsEngine : VoiceEngine`，封装 sherpa-onnx `KeywordSpotter`。`init(modelDir, threshold=0.10)` 从模型目录读取 `tokens.txt / encoder.int8.onnx / decoder.onnx / joiner.int8.onnx / keywords.txt`；`feedPcm(int16*)` 把采样转成 float，经 AcceptWaveform 送入后反复 Decode，命中后 Reset 并 `emit wakeWordDetected`。文件末尾是 JNI 入口 `Java_com_yiban_elder_AudioCapture_onPcm`，通过全局指针 `g_current` 找到引擎。只在 Android 下编译。 |
| `android/src/com/yiban/elder/AudioCapture.java`（新增，134 行） | 用 `AudioRecord`（VOICE_RECOGNITION 音源、16 kHz、单声道、PCM16）开一条采集线程，每读到一块就调用 `native onPcm(short[], int)`；`start(ctx)` 和 `stop()` 是静态同步方法。 |
| `CMakeLists.txt`（+3 行） | 两个源文件加入 `SPEECH_SOURCES`（仅 Android）。 |
| `docs/语音唤醒词_S4_设计.md`（新增，81 行） | 列出现状、实现链路、还缺什么（模型进 assets、工厂接线、前台服务、权限），以及验收方法。 |

第 2 个提交 `662a842` 修了三处问题，经核实都改对了：成员改为 `const` 指针；AcceptWaveform 改为传入 float；`stop()` 改成先 join 再 release，并去掉 loop 末尾的 synchronized，避免死锁。远端旧分支 `feat/voice-kws`（`2b96a77`，对应已关闭的 #16）里仍是修复前那份编不过的版本。

---

## 2. 问题清单（按优先级）

> 严重度口径：**P0** 指本 PR 内就该改（安全问题、必崩、功能做不到 PR 声称的效果）；**P1** 指接线之前必须解决，否则接上就出问题；**P2** 指边角问题或可维护性；**nit** 指风格和注释。
> 行号以 PR 分支 `origin/feat/ag2-kws` 为准，main 上的文件会特别注明。

### P0-1　“救命”和唤醒词走同一个信号，SOS 链路不通；修好后又有误报风险

- **位置**：`src/voice/kws_engine.cpp:170-175`（`drainResult`）、`keywords.txt` 示例（设计文档 :37-38、:73）
- **现状**：`drainResult` 对所有命中只执行一次 `emit wakeWordDetected(word)`。`VoiceEngine::sosWordDetected`（`voice_engine.h:38`）在整个仓库里没有任何地方发出。VoiceVM 收到 wakeWordDetected 后进入 `handleWakeWord`（main `voice_vm.cpp:172-181`），只回一句“我在，您说。”，不会发出 `sosWordHeard`，`DeviceVM::sos(1)`（main `device_vm.cpp:203-209`）也就不会被调用。设计文档 §4 第 3 步写着“喊「救命」，应直接进 SOS”，照这个去验收必然失败，而这是一条**安全相关**的验收项。
- **第二层风险（查漏轮发现）**：路由修好之后，“救命”只有 2 个音节，所有关键词又共用一个偏松的阈值 0.10（`c-api.h` 注释写明“值越大越保守”）。而 `DeviceVM` 收到 `sosWordHeard` 后直接 `sos(1)`，代码注释写明“不经过二次确认”，`sos()` 会同时拨电话、发短信。结果是电视剧里一句“救命”就会真的打给家人。现有验收标准只规定了误唤醒次数，没有误报 SOS 的指标。
- **建议**：
  1. 按关键词分流，呼救词表和 VoiceVM 的 `kSosWords` 共用同一份（抽到不依赖 sherpa 的纯函数里，桌面也能测，见 P2-6）。KWS 返回的是 `@` 后面的完整显示词（`c-api.h`：“typically the surface form without spaces”），所以用**精确匹配**，不要用 `contains`。
  2. 在 `keywords.txt` 里给呼救词单独设更严的阈值，最好要求连喊两遍。sherpa 的关键词文件支持逐词写加分和阈值，格式是 `tokens :boost #threshold @显示词`。本机头文件里没有写这个语法，要以所用 sherpa 版本的文档为准，并用 `text2token` 核对 token 拆分是否正确：
     ```
     x iǎo b àn x iǎo b àn :1.5 #0.15 @小伴小伴
     j iù m ìng j iù m ìng :2.0 #0.35 @救命救命
     ```
  3. **只对 KWS 来源**的 SOS 加一道短确认，按钮触发的 SOS 保持现状。VoiceVM 发 `sosWordHeard(word, source)`；DeviceVM 遇到 `source == "kws"` 时先念“要帮您联系家人吗？”，倒计时 5 秒，期间说“不用”或按取消就作罢，超时则 `sos(1)`。超时默认发出，兼顾安全。日志里记下 source，方便统计误报。
  4. 设计文档 §4 增加验收项：电视背景音 2 小时，误报 SOS 次数为 0。

### P0-2　引擎析构和 JNI 采集线程没有同步，会出现 use-after-free

- **位置**：`kws_engine.cpp:27`（`KwsEngine *g_current`）、`:37-50`（析构）、`:137-140`（先检查后加锁）、`:185`（JNI 线程不加锁直接读 `g_current`）
- **现状**：析构函数不拿 `g_feedMutex`，也不停止采集，就直接 Destroy spotter 和 stream。JNI 线程可能已经执行完 `engine = g_current`，正在 `SherpaOnnxDecodeKeywordStream` 里推理，结果在已释放的句柄上继续运行，导致 SIGSEGV。另外，`g_current` 在两个线程之间无同步地读写，本身就是数据竞争（UB）。VoiceVM 挂在 `QCoreApplication` 下，退出时会析构引擎，这是最容易撞上的时机。将来如果把 init 改成异步（见 P1-2），worker 线程写 `m_spotter`、JNI 线程读 `m_spotter`，竞争会更明显。构造函数里无条件执行 `g_current = this`，多实例时后建的会抢走回调（nit）。
- **建议**：用**同一把锁**同时保护 `g_current` 和 sherpa 句柄。JNI 回调在锁内完成“读指针 + 喂数据”。只给析构加锁、在锁外读指针仍然有漏洞：`stop()` 的 join 超时之后，采集线程可能已经拿到旧指针，正在等这把锁。
  ```cpp
  namespace {
  QMutex g_mutex;                  // 同时保护 g_current 和 sherpa 句柄
  KwsEngine *g_current = nullptr;  // 只在持锁时读写；init 成功后再设置，不要在构造函数里设
  }

  KwsEngine::~KwsEngine()
  {
      Platform::stopAudioCapture();   // P1-1 新增；必须在加锁前调用：stop 要 join 的线程可能正在等这把锁
      QMutexLocker lock(&g_mutex);
      if (g_current == this) g_current = nullptr;
      if (m_stream)  SherpaOnnxDestroyOnlineStream(m_stream);
      if (m_spotter) SherpaOnnxDestroyKeywordSpotter(m_spotter);
      m_stream = nullptr;
      m_spotter = nullptr;
  }

  extern "C" JNIEXPORT void JNICALL
  Java_com_yiban_elder_AudioCapture_onPcm(JNIEnv *env, jclass, jshortArray samples, jint count)
  {
      if (!samples || count <= 0 || count > env->GetArrayLength(samples)) return;
      jshort *data = env->GetShortArrayElements(samples, nullptr);
      if (!data) return;
      {
          QMutexLocker lock(&g_mutex);
          if (KwsEngine *e = g_current)
              e->feedPcmLocked(reinterpret_cast<const qint16 *>(data), int(count));
      }
      env->ReleaseShortArrayElements(samples, data, JNI_ABORT);
  }
  ```
  `feedPcmLocked` 的写法见 P2-1，它把“每次 decode 后取结果”“按词分流”“切回主线程发信号”三件事一起做了。

### P0-3　`AudioCapture` 的会话竞态、异常没有兜底、启动结果没有检查

- **位置**：`AudioCapture.java:46-84`（start）、`:86-102`（loop）、`:110-129`（stop）
- **现状**（三条都核实过）：
  1. **stop 之后紧接 start 会串线**。`loop()` 每轮都读静态的 `sRecord` 和 `sRunning`，退出时还会无条件执行 `sRunning = false`。阻塞 `read` 每次读 0.5 秒（见 P2-2），再加上解码耗时，`join(500)` 经常超时。超时后 `stop()` 照样 release。此时如果马上 `start()`，旧线程会读到新会话的 `AudioRecord`，两个线程交替喂数据，KWS 流被打乱；或者旧线程收尾时把 `sRunning` 清零，新线程随即退出，新的 `AudioRecord` 一直在录音却没人读，麦克风绿点常亮。单独调用 `stop()` 不会出现 NPE，因为循环条件已经是 false。这个窗口要等接线后（唤醒后让出麦克风、设置开关、生命周期切换）才会遇到。
  2. **采集线程里一个 try/catch 都没有**。文件头写着“采集线程的异常一律降级为停止采集”，但代码里并没有实现。Android 上非主线程出现未捕获的 Throwable 会杀掉整个进程，闹钟、SOS、设备心跳都会一起挂掉。最现实的触发路径是：将来 `ListenService` 被系统以 START_STICKY 在没有 Qt 的进程里拉起，`onPcm` 抛 `UnsatisfiedLinkError`。仓库里已有的 `YibanPlatform.onVoiceResult` 包了 `catch (Throwable)`，这里漏掉了。
  3. **`startRecording()` 的结果没有检查**。麦克风被通话或其他 App 占用时，它不抛异常，只是 `getRecordingState()` 仍为 STOPPED，`start()` 却返回 true。随后 `read` 可能一直返回 0，`if (read <= 0) continue;` 就变成忙等，占满一个 CPU 核（根据 AOSP 逻辑推断，需真机确认）。另外，`read < 0` 时 break 之后没有 release，旧对象泄漏。
- **建议**：每个会话持有自己的 `AudioRecord` 引用和停止标志，由采集线程在 finally 里负责释放；`stop()` 先调用 `rec.stop()` 让阻塞的 read 返回，再 join。下面是完整草案（read 块按 P2-2 改为 100 ms；并发调用 stop 和 release 的边界需要真机验证）：
  ```java
  private static final int CHUNK_SAMPLES = SAMPLE_RATE / 10;   // 每次读 100 ms，单位是样本数

  private static final class Session {
      final AudioRecord rec;
      volatile boolean running = true;
      Thread thread;
      Session(AudioRecord r) { rec = r; }
  }
  private static Session sSession;     // 只在 synchronized 方法里读写
  private static Thread sLastThread;

  public static synchronized boolean start(Context ctx) {
      if (sSession != null && sSession.running) return true;
      if (sLastThread != null && sLastThread.isAlive()) {          // 等上一个会话彻底收尾
          try { sLastThread.join(1000); } catch (InterruptedException e) { Thread.currentThread().interrupt(); }
          if (sLastThread.isAlive()) { Log.w(TAG, "旧采集线程未退出，暂不重启"); return false; }
      }
      if (!canRecord(ctx)) { Log.w(TAG, "没有 RECORD_AUDIO 权限，不采集"); return false; }
      final int minBytes = AudioRecord.getMinBufferSize(SAMPLE_RATE,
              AudioFormat.CHANNEL_IN_MONO, AudioFormat.ENCODING_PCM_16BIT);   // 单位是字节
      if (minBytes <= 0) return false;
      final int bufBytes = Math.max(minBytes, SAMPLE_RATE * 2);              // 至少 1 秒的环形缓冲
      final AudioRecord rec;
      try {
          rec = new AudioRecord(MediaRecorder.AudioSource.VOICE_RECOGNITION, SAMPLE_RATE,
                  AudioFormat.CHANNEL_IN_MONO, AudioFormat.ENCODING_PCM_16BIT, bufBytes);
      } catch (RuntimeException e) { Log.w(TAG, "创建 AudioRecord 失败: " + e); return false; }
      if (rec.getState() != AudioRecord.STATE_INITIALIZED) { rec.release(); return false; }
      try { rec.startRecording(); } catch (IllegalStateException e) { rec.release(); return false; }
      if (rec.getRecordingState() != AudioRecord.RECORDSTATE_RECORDING) {
          Log.w(TAG, "麦克风被占用，startRecording 未生效"); rec.release(); return false;
      }
      final Session s = new Session(rec);
      s.thread = new Thread(() -> loop(s), "yiban-audio-capture");
      sSession = s;
      sLastThread = s.thread;
      s.thread.start();
      return true;
  }

  private static void loop(Session s) {
      android.os.Process.setThreadPriority(android.os.Process.THREAD_PRIORITY_URGENT_AUDIO);
      final short[] buf = new short[CHUNK_SAMPLES];
      int zeroReads = 0;
      try {
          while (s.running) {
              final int n = s.rec.read(buf, 0, buf.length);
              if (n < 0) { Log.w(TAG, "read=" + n + "，停止采集"); break; }
              if (n == 0) {                                   // 防忙等
                  if (++zeroReads > 50) { Log.w(TAG, "连续读到 0，判定麦克风不可用"); break; }
                  Thread.sleep(20);
                  continue;
              }
              zeroReads = 0;
              onPcm(buf, n);
          }
      } catch (Throwable t) {                                 // 包括 UnsatisfiedLinkError
          Log.w(TAG, "采集线程异常，停止采集", t);
      } finally {
          s.running = false;                                  // 只改本会话的标志
          try { s.rec.stop(); } catch (IllegalStateException ignored) { }
          s.rec.release();                                    // 由采集线程负责释放
      }
  }

  public static synchronized void stop() {
      final Session s = sSession;
      sSession = null;
      if (s == null) return;
      s.running = false;
      try { s.rec.stop(); } catch (IllegalStateException ignored) { }   // 让阻塞的 read 立即返回
      if (s.thread != Thread.currentThread()) {
          try { s.thread.join(1000); } catch (InterruptedException e) { Thread.currentThread().interrupt(); }
      }
  }
  ```

### P0-4　模型文件名和官方包不一致，按文档放置必定加载失败

- **位置**：`kws_engine.cpp:58-62`；设计文档 :46-49
- **现状**：代码里写死的是短名 `encoder.int8.onnx / decoder.onnx / joiner.int8.onnx`，文档说这些就是官方包“解出来的 4 个文件”。但仓库里有两处证据表明，同一个包（`sherpa-onnx-kws-zipformer-wenetspeech-3.3M-2024-01-01-mobile`）里的原名带后缀，比如 `encoder-epoch-12-avg-2-chunk-16-left-64.int8.onnx`：一处是本仓库自己的 `tools/voice_demo/kws_demo.py:35-37`，另一处是 `c-api.h:1671-1678` 的官方示例。照文档原样放进 assets，`SherpaOnnxCreateKeywordSpotter` 会返回 NULL。这个失败也没有任何提示：`errorOccurred` 发出时 VoiceVM 还没有 connect（见 P1-2），代码里也没有日志（见 P2-5）。另外，`keywords.txt` 不在官方包里，需要用 sherpa 的 `text2token` 按该模型的 `tokens.txt` 生成。文档写的路径 `assets/models/kws/` 少了 `android/` 前缀，与现有的 `android/assets/models/tts-vits-icefall-zh-aishell3/` 不一致。
- **建议**：代码直接使用官方原名，省掉一步人工改名。把 5 个文件名抽成一份常量清单，和 `AssetExtractor::ensureExtracted` 共用（`assets:/` 不能列目录，必须显式给出清单）。`init` 里先逐个检查 `QFileInfo::exists`，缺哪个文件就在错误信息和日志里写明。文档里的路径改为 `android/assets/models/kws-zipformer-wenetspeech-3.3M/`（运行时路径 `assets:/models/kws-zipformer-wenetspeech-3.3M`）。

### P1-1　没有调用方去开关麦克风；绕过了 Platform 层；唤醒之后的整句识别也没接通

- **位置**：`kws_engine.cpp:116-130`；main `device_vm.cpp:154, 863, 875-906`；main `platform.h:9`
- **现状**：
  1. 在 Java 和 C++ 里都找不到任何对 `AudioCapture.start/stop` 的调用。`KwsEngine::startListening/stopListening` 只是切换 `m_listening` 标志。所以照设计文档 §3 把模型、工厂、前台服务三项补齐之后，KWS **仍然收不到任何 PCM**。文档的待办清单漏掉了“谁来开麦”这一步。
  2. 即使后来有人在别处开了麦，VoiceVM 的“关语音”和“播报期间暂停监听”也只是在 C++ 侧把 PCM 丢掉，`AudioRecord` 一直在录。Android 12 以上状态栏的麦克风绿点会常亮，这既是隐私问题，也费电。
  3. 这次在 `kws_engine.cpp` 里单独开了 JNI 入口，Java 类也不经过 `YibanPlatform`/`Platform`。这和 main `platform.h:9` 的约定（“平台层是全仓库唯一允许碰 Android 系统服务的地方”）以及接口冻结清单 §4.5 规则 4（JNI 回调统一切回主线程）不一致。
  4. **唤醒之后的“听一句”没有接上**。设计文档说“唤醒后仍走现有 SpeechRecognizer（B2-9）拿整句”，但 `Platform::startVoiceListening` 在仓库里唯一的调用方是 `DeviceVM::startVoiceConfirm`（提醒页语音确认）。识别结果通过 `setVoiceResultListener` 这个**唯一的全局回调**，被 `DeviceVM::onVoiceResult` 独占，没有 occurrenceId 时只会弹出 toast“没听清”。KwsEngine 也从不发 `utteranceDetected`。所以“唤醒 → 说一句 → 助手回答”这条链路完全不通。VoiceVM 的状态机也接不上：`handleWakeWord` 先切到 thinking，`say()` 立刻又改成 speaking，播完后直接回到 listening，没有任何路径去“听一句”。
  5. KWS 占着 `AudioRecord` 的时候再启动系统 SpeechRecognizer，按 Android 10 以上的并发采集规则，两者中会有一方被静音（哪一方取决于 ROM，需要在 HyperOS 真机上验证）。B2-9 的语音确认也会受影响。
- **建议**：
  - 在 Platform 层增加 `bool startAudioCapture()` 和 `void stopAudioCapture()`，写法照 `platform.cpp` 里现有的 `QJniObject::callStaticMethod`，桌面上是空实现。`KwsEngine::startListening/stopListening` 改为通过它们真正开关麦克风；启动失败时发出 `errorOccurred("mic_unavailable", …)`。
  - 在 `VoiceEngine` 上增加 `virtual void listenUtterance()`，流程是：唤醒应答播完 → 停止 KWS 采集 → `Platform::startVoiceListening()` → 拿到结果（成功、失败、超时都算）→ 交给 `VoiceVM::handleUtterance` → 恢复 KWS 采集。**不要**让 VoiceVM 再调用一次 `setVoiceResultListener`，那样会把 DeviceVM 的回调覆盖掉，导致提醒语音确认失效。应该在 DeviceVM 里加一个由 `listenUtterance` 路径置位的 `m_voiceForAssistant` 标志，在 `onVoiceResult` **最开头**（排在 SpeakSlow/SpeakLoud 分支之前）判断并分流；或者把 Platform 的回调改成带来源标签的版本。
  - `DeviceVM::startVoiceConfirm` 之前先调用 `stopAudioCapture()`，识别结束后再恢复。
  - 3 秒超时对“问一句话”来说偏短，建议给 `startVoiceListening` 加一个超时参数。

### P1-2　工厂接线方案有缺陷：同步 init 会卡主线程，错误会丢，可用性无法刷新

- **位置**：main `voice_engine.cpp:43-46`、main `voice_vm.cpp:44-65`；`kws_engine.h:25`
- **现状**：设计文档建议在 `createVoiceEngine()` 里“Android 且模型存在 → `KwsEngine::init(dir)`”。照这样接线会出三个问题：
  1. 工厂是在 VoiceVM 构造函数里调用的，等于在启动阶段的主线程上同步解压 assets（首次启动）并加载 ONNX。同类代码 `SpeechSynthesizer`、`AlarmTts` 都明确要求放到后台线程（`speechsynthesizer.h:46`；`alarm_tts.cpp:95-117` 用的是 QtConcurrent 加 QFutureWatcher）。
  2. `init` 失败时发出的 `errorOccurred`，比 VoiceVM 的 connect（`voice_vm.cpp:56-59`）还早，错误就丢了。
  3. VoiceVM 只在构造时读一次 `available()`（`:65`）。如果改成异步加载，加载完成后状态会一直停在 unavailable。
- **建议**：照 `AlarmTtsRenderer` 的写法增加 `KwsEngine::initAsync()`：在后台线程里执行 `AssetExtractor::ensureExtracted(assetDir, AppDataLocation + "/models/…", kModelFiles)`，然后 `init`。回到主线程后，先设置一个只在主线程写的 `m_ready` 标志（`available()` 返回它，不要直接读 `m_spotter`），再设置 `g_current`，最后通知 VoiceVM 刷新状态。`available` 属性的 NOTIFY 已经是 `stateChanged`，所以只需给 VoiceVM 加一个公开的刷新入口，内部调用 `syncEngineState()`，不必新增信号。模型要放在 `AppDataLocation`，不要放缓存目录：缓存目录可能被系统清掉，而 KWS 模型是常驻的。工厂里引用 `KwsEngine` 的地方要用 `#ifdef Q_OS_ANDROID` 包起来，因为 `voice_engine.cpp` 在桌面上也会编译。

### P1-3　后台和灭屏时麦克风只会收到静音；清单里没有麦克风类前台服务

- **位置**：main `android/AndroidManifest.xml:25-28, 113-128`；设计文档 :15、:52-53
- **现状**：设计文档说“灭屏后 AudioRecord 会被系统掐”，这个说法不准确。Android 9 起，后台 App 的 `AudioRecord` **不会报错，只会持续收到全零的静音**，于是 loop 永远检测不到异常，KWS 也永远不会命中，现场表现就是“唤醒词失灵，但一切看起来都正常”。Android 11 起，麦克风属于 while-in-use 权限。Android 14 要求声明 `FOREGROUND_SERVICE_MICROPHONE`，并且 `startForeground` 时要带上 MICROPHONE 类型。Android 15 起，不能从 `BOOT_COMPLETED` 启动 microphone 类型的前台服务。目前清单里只有 `mediaPlayback`（AlarmService）和 `connectedDevice`（ConnectionService）两种类型。文档 §1 说前台服务“只有 AlarmService”，也不准确，实际还有 ConnectionService。
- **建议**：`ListenService` 使用 `foregroundServiceType="microphone"`，清单里加上 `FOREGROUND_SERVICE_MICROPHONE`，并且**只能在 Activity 可见时启动**，不能从 BootReceiver 或闹钟广播里启动。不建议把 microphone 类型合并进 ConnectionService：ConnectionService 会在设备连接时从后台启动，带上 microphone 类型会导致 startForeground 抛异常，连带 BLE 保活一起失效，而且两者的生命周期也不同。在 loop 里加一个静音检测，比如连续 N 秒全为零就上报 `errorOccurred("mic_silenced")`，方便真机排查。

### P1-4　常开麦克风缺少知情同意和用户开关；麦克风权限被定为“可选”，和安全功能相矛盾

- **位置**：main `voice_vm.h:115`、`voice_vm.cpp:105-110`、`qml/SettingsPage.qml:189-197`、`qml/Fmt.qml:190-192`
- **现状**：`VoiceVM::m_enabled` 默认就是 true，不保存到 QSettings，QML 里也没有任何地方绑定 `VoiceVM.enabled`。设置页唯一的语音开关是 `DeviceVM.voiceEnabled`（“语音播报 / 到点会读”），它管的是 TTS。所以设计文档里“进设置开语音”打开的其实是播报，用户**没有办法关掉常开监听**。仓库里也没有任何隐私告知。另外，`Fmt.optionalPermission` 把麦克风定为“可选、首页不提醒”。一旦“救命”成了 SOS 的入口，麦克风没有授权时这条安全通道就会悄悄失效，也不会有人被提醒。
- **建议**：`VoiceVM.enabled` 默认改为 false 并保存到本地（照 `settings->voiceEnabled()` 的写法，加一个 `voice/listenEnabled`）。设置页加一行独立开关，例如标题“叫一声就应”，副标题“开启后会一直在本机听‘小伴小伴’，声音不上传”；第一次打开时弹出告知。开关打开后，把麦克风改为必需权限：`optionalPermission(key)` 返回 `key === "microphone" && !VoiceVM.enabled`，没有授权时首页提示“喊救命需要麦克风”。`ListenService` 的常驻通知里写明“正在听唤醒词”，并提供“关闭”按钮。

### P1-5　“播报期间暂停监听”有漏洞

- **位置**：main `voice_vm.cpp:156, 172-181`；`kws_engine.cpp:137-140`；main `device_vm.cpp:805-806`
- **现状**：`say()` 只在 `m_state == "listening"` 时才暂停引擎，而 `handleWakeWord` 已经先把状态改成了 thinking，所以播“我在，您说。”的时候 KWS 一直在收音。系统 TTS 没有结束回调，DeviceVM 是按“每字 200 ms”估算播报时长的，估短了 KWS 就会提前恢复。AlarmService 用 MediaPlayer 响铃，不经过 `say()`，响铃期间 KWS 也不会暂停。另外，`feedPcm` 在锁外检查 `m_listening`，`stopListening` 返回之后，仍可能有一块 PCM 被送进去并命中。
- **建议**：暂停条件改为“只要不是 speaking 就暂停”（`m_state != u"speaking"`），这在 off 和 unavailable 状态下也是无害的空操作。`m_listening` 的检查挪到锁里（P2-1 的写法已经这样做了）。恢复监听后丢弃大约 300 ms 的 PCM。等 TTS 改用 `UtteranceProgressListener.onDone` 之后，就可以去掉按字数估算的做法。如果按 P1-1 引入了“唤醒后听一句”，唤醒应答结束后应转入整句识别，而不是恢复 KWS，这两处要一起改。

### P2-1　decode 与取结果的顺序、持锁时长、发信号的线程

- **位置**：`kws_engine.cpp:137-176`
- **现状**：代码先在 while 循环里把所有可解码的块全部 decode 完，最后才取一次结果。头文件示例和官方用法都是“每次 decode 之后立即取结果，命中就 reset”。按现在的写法，同一批里先后两次命中只能拿到后一次，reset 也被推迟了（这一点基于对 sherpa 实现的推断，标为不确定）。`emit` 是在持有 `g_feedMutex` 时、在 Java 线程里发出的。目前 VoiceVM 的 connect 是 AutoConnection，会自动转成 Queued，所以没出问题；但只要以后有人改成 DirectConnection，又在槽里调用 `stopListening()`，就会对非递归的 QMutex 重复加锁，造成死锁。持锁 decode 一整块 0.5 秒音频，期间主线程调用 `stopListening` 也要等待。每次 `feedPcm` 还会新分配一个 `std::vector`，而注释写的是“每块 0.1 秒左右”，与实际不符。
- **建议**：
  ```cpp
  // 只在 JNI 线程、持有 g_mutex 时调用
  void KwsEngine::feedPcmLocked(const qint16 *samples, int count)
  {
      if (!m_spotter || !m_stream || !m_listening || count <= 0) return;   // 检查放在锁内
      m_pcm.resize(size_t(count));                                           // 复用成员缓冲
      for (int i = 0; i < count; ++i) m_pcm[size_t(i)] = samples[i] / 32768.0f;
      SherpaOnnxOnlineStreamAcceptWaveform(m_stream, kSampleRate, m_pcm.data(), count);
      while (SherpaOnnxIsKeywordStreamReady(m_spotter, m_stream)) {
          SherpaOnnxDecodeKeywordStream(m_spotter, m_stream);
          const SherpaOnnxKeywordResult *r = SherpaOnnxGetKeywordResult(m_spotter, m_stream);
          QString word;
          if (r && r->keyword && *r->keyword) word = QString::fromUtf8(r->keyword);
          if (r) SherpaOnnxDestroyKeywordResult(r);
          if (word.isEmpty()) continue;
          SherpaOnnxResetKeywordStream(m_spotter, m_stream);
          qInfo().noquote() << "kws: hit" << word;
          // 切回引擎所在线程再发信号（接口冻结清单 §4.5 规则 4）；对象如果已经析构，这个事件会被直接丢弃
          QMetaObject::invokeMethod(this, [this, word] {
              if (isSosKeyword(word)) emit sosWordDetected(word);   // P0-1
              else                     emit wakeWordDetected(word);
          }, Qt::QueuedConnection);
      }
  }
  ```
  此外，`startListening` 时最好重建一次 stream，而不是只 Reset。Reset 是否会清掉特征提取器里还没解码的帧，目前不确定。

### P2-2　缓冲区单位混用；每次读 0.5 秒

- **位置**：`AudioCapture.java:55-66, 87`
- **现状**：`getMinBufferSize` 返回的是**字节数**，而 `Math.max(minBuf, SAMPLE_RATE / 2)` 把它和样本数混在一起比较。结果 `bufSize` 一边被当作 `short[]` 的长度（样本数），一边又以 `bufSize * 2` 作为字节数传给构造函数。在常见设备上，单次读取和内部环形缓冲**都是 0.5 秒**，没有任何余量：解码或 GC 一旦超过 0.5 秒就会 overrun 丢样，唤醒延迟最多增加 0.5 秒，而且 0.5 秒的阻塞读也正是 P0-3 里 `join(500)` 经常超时的直接原因。注释里写的“减少欠载”方向也不对，采集端真正的风险是 overrun，不是 underrun。
- **建议**：P0-3 的草案里已经改好了：环形缓冲至少 1 秒（单位是字节），每次读 100 ms（单位是样本数），两种单位分别命名。

### P2-3　推理参数偏离官方示例，而且全部写死

- **位置**：`kws_engine.cpp:74, 78-81`
- **现状**：`c-api.h:1681-1689` 针对**同一个模型**给出的示例参数是 `num_threads = 1, keywords_score = 3.0, keywords_threshold = 0.1`；PR 用的是 `num_threads = 2, keywords_score = 1.0`。3.3M 的模型开两个线程几乎拿不到延迟上的好处，却会让 ONNX Runtime 多开一个 intra-op 线程，在常驻场景下更耗电（具体耗多少要在真机上测）。把 score 从 3.0 降到 1.0，关键词更难胜出，召回会下降。设计文档里“0.25 太严会漏”的经验，很可能和这个参数有关。另外，线程数、score、阈值、`max_active_paths` 全都写死在代码里，真机调参只能改代码再重新出包。
- **建议**：先对齐官方示例（`num_threads = 1, keywords_score = 3.0`），再在此基础上调阈值。把参数收拢成一个 `struct KwsParams`，可以从模型目录下的 `kws.json` 或 QSettings 读取。验收里加一项功耗指标：灭屏常驻 1 小时的耗电量和 CPU 占用，用 `dumpsys batterystats` 记录。

### P2-4　设计文档里的阈值“实测”结论在仓库里找不到记录

- **位置**：设计文档 :41
- **现状**：文档写“合成音实测：0.25 太严会漏，0.05 容易误触发”，但 `tools/voice_demo` 的“已验证”表里只记录了 0.10 一个值，`kws_demo.py` 和 `selftest.py` 用的也都是 0.10。另外，0.10 是 `init()` 的参数，不是文档里说的“构造函数参数”。
- **建议**：改成“默认 0.10（沿用 kws_demo 和 selftest）；0.25 与 0.05 的对比实验还没有记录，补跑后写进 `tools/voice_demo/README.md` 的已验证表”。

### P2-5　没有任何日志，文档里的验收步骤无法执行

- **位置**：`kws_engine.cpp` 全文；设计文档 :72
- **现状**：`kws_engine.cpp` 里没有一行 `qDebug`、`qInfo` 或 `qWarning`，`config.debug = 0`，`AudioCapture` 的 TAG 又是 `"AudioCapture"`。所以文档里的 `adb logcat | grep -i kws`，命中时看不到任何输出，init 失败时也看不到。
- **建议**：在 init 成功和失败、命中、AudioCapture 启停这几处各打一行日志，统一用 `qInfo().noquote() << "kws:" << …` 的格式，Java 侧的 TAG 改为 `"kws.AudioCapture"`。这样真机排查就能按团队的老办法来：用户手动操作，我们看日志。

### P2-6　KWS 逻辑和 VoiceVM 都没有单测

- **位置**：`tests/CMakeLists.txt:158-167`；main `voice_vm.cpp:44`
- **现状**：`tst_voice` 只测了 `VoiceIntent`。本 PR 的代码全部包在 Android 条件编译里，桌面上没有可测的部分。VoiceVM 在构造函数里直接调用全局工厂，没法注入假引擎，所以 P0-1、P1-1、P1-5 这类路由和状态机问题现在都测不到。
- **建议**：新建 `src/voice/kws_logic.{h,cpp}`，不依赖 sherpa，放进 `VM_SOURCES`。里面放几个纯函数：`pcm16ToFloat`、`isSosKeyword`/`classifyKeyword`，以及 `displayWordsFromKeywords`（解析 `keywords.txt` 每行 `@` 后面的显示词）。照 `tst_voice` 的写法加一个 `tst_kws`。另外给 VoiceVM 加一个测试用构造函数 `VoiceVM(VoiceEngine *engine, QObject *parent)`，测试里直接 new 一个 FakeEngine 传进去，不要走 `instance()` 单例，否则多个用例之间会共享状态。用它断言三件事：呼救词会发出 `sosWordHeard`；唤醒后会调用 `listenUtterance`；`say` 期间会调用 `stopListening`。

### nit

| # | 位置 | 问题 | 建议 |
|---|---|---|---|
| N-1 | `kws_engine.cpp` 多处 | 用的是 `#if defined(ANDROID)`。NDK 确实会加 `-DANDROID`，能编过，但仓库约定用 `Q_OS_ANDROID`，而且这个文件只在 Android 下编译，`#else` 分支是走不到的死代码 | 统一改成 `Q_OS_ANDROID`；或者参照 `speechsynthesizer.cpp` 去掉条件编译，把纯逻辑拆到 `kws_logic` |
| N-2 | `kws_engine.{h,cpp}:110-114, 43` | `m_wakeWord` 从来没有赋值，`wakeWord()` 和基类一样返回写死的“小伴小伴” | 删掉这个覆盖和成员；等唤醒词可配置时，再从 `keywords.txt` 解析 |
| N-3 | `AudioCapture.java:21` | 注释说 JNI 入口在 `src/voice/kws_engine_jni.cpp`，这个文件不存在，和第 132 行的说法也矛盾 | 改为“见 `src/voice/kws_engine.cpp` 末尾的 `Java_com_yiban_elder_AudioCapture_onPcm`” |
| N-4 | `kws_engine.cpp:183-193` | JNI 没有校验 `count` 不超过数组长度 | 见 P0-2 草案中的 `GetArrayLength` 校验 |
| N-5 | `kws_engine.h:2-3` | 只发基类信号，所以没有 `Q_OBJECT`，后果是 `qobject_cast<KwsEngine*>` 不能用 | 目前可以接受；以后如果要发自己的信号，记得补上 `Q_OBJECT` |
| N-6 | 远端分支 | `origin/feat/voice-kws`（`2b96a77`，对应 #16）里是修复前编不过的版本，还没删 | #16 已经关闭，建议在 GitHub 上把这个分支删掉，并在 #17 的描述里注明“替代 #16” |

---

## 3. 接线待办（下一个 PR）

PR 文档 §3 只列了 4 项，按审计结论完整的顺序应当是：

1. **模型进 assets**：放到 `android/assets/models/kws-zipformer-wenetspeech-3.3M/`，使用官方原名（P0-4）；`keywords.txt` 用 `text2token` 生成，呼救词单独设阈值（P0-1）。
2. **Platform 层开关麦克风**：新增 `startAudioCapture/stopAudioCapture`，`KwsEngine::start/stopListening` 通过它们真正开关麦克风（P1-1）。
3. **工厂异步接线**：`initAsync`，回到主线程后刷新 VoiceVM 状态（P1-2）。
4. **唤醒后听一句**：`listenUtterance`，先停 KWS 采集，再起 SpeechRecognizer，结果按来源分发给 VoiceVM，完成后恢复采集（P1-1）。
5. **KWS 来源的 SOS 二次确认**（P0-1）。
6. **设置页加“叫一声就应”开关并保存**，第一次打开时告知，开启后麦克风改为必需权限（P1-4）。
7. **ListenService**：microphone 类型、`FOREGROUND_SERVICE_MICROPHONE`、只在前台时启动，加静音检测（P1-3）。
8. **单测**：`tst_kws` 加上 VoiceVM 假引擎测试（P2-6）。
9. **真机验收**（用户手动操作、我们看日志）：喊醒命中率；电视背景下误唤醒不超过 1 次/小时、误报 SOS 0 次/2 小时；灭屏常驻 1 小时的功耗；唤醒期间与提醒页“说话确认”是否会抢麦克风。

## 4. PR 自带设计文档（`docs/语音唤醒词_S4_设计.md`）的修订清单

| 位置 | 原文要点 | 问题 | 改成 |
|---|---|---|---|
| §1 表“识别”行 | 系统 SpeechRecognizer（B2-9） | 这一行本身是对的；但没说明这条链路**只服务于提醒页的语音确认**，结果被 DeviceVM 独占 | 补一句“只用于提醒页确认；结果进 `DeviceVM::onVoiceResult`；WhisperManager 没有编进 CMake” |
| §1 表“前台服务”行 | 只有响铃用的 AlarmService | 实际还有 ConnectionService（connectedDevice） | “AlarmService（mediaPlayback）、ConnectionService（connectedDevice），没有麦克风类” |
| §2 数据流 | handleWakeWord → 切到 thinking，念“我在，您说。” | 实际是 thinking 一闪而过就切到 speaking，播完回到 listening；这句话经 DeviceVM 用系统 TTS 播出，夜间安静时会被静音 | 照实写，并补出“救命 → `sosWordDetected` → `sosWordHeard` → `DeviceVM::sos(1)`”这一支（待实现） |
| §2 | 唤醒后仍走现有 SpeechRecognizer 拿整句 | 这一步还没接线 | “尚未接通”，并附上 P1-1 的方案 |
| §2 | 阈值 0.10，“构造函数参数”，“合成音实测 0.25/0.05” | 实际是 `init` 参数；对比实验在仓库里没有记录 | 见 P2-4 |
| §3 第 1 步 | 4 个文件用短名，路径 `assets/models/kws/`，“照抄 TTS 即可” | 文件名不对；路径少了 `android/`；“照抄即可”漏掉了异步加载和显式清单两个前提；TTS 实际解压到 AppDataLocation，不是缓存目录 | 见 P0-4、P1-2 |
| §3 | 只列了 4 项 | 漏了谁来开麦、整句识别交接、隐私开关、SOS 确认 | 换成本文 §3 的 9 项 |
| §3 第 3 步 | 灭屏后 AudioRecord 会被系统掐 | 实际是收到静音，不会报错；还漏了 `FOREGROUND_SERVICE_MICROPHONE`，以及“只能在前台启动” | 见 P1-3 |
| §3 第 4 步 | `RECORD_AUDIO` 已在权限页的 7 项里 | 这句属实（6 项系统权限加电池白名单）；但没说明麦克风是“可选项、首页不提示” | 补一句，见 P1-4 |
| §4 构建命令 | 用 `<Qt android kit>` 占位 | 本仓库要求 Qt 6.11.1 和 arm64 kit | 直接引用 README“运行”一节的 APK 命令 |
| §4“能跑” | 进设置开语音；`grep -i kws` 应看到命中；喊救命进 SOS | 工厂、开麦、模型、开关、日志全都没有，这一节在本 PR 的状态下做不了；“开语音”打开的其实是播报 | 标成“完成 §3 接线后才能验”；增加误报 SOS 和功耗两项验收 |
| §5 | 离线整句识别接 WhisperManager | WhisperManager 没有编进工程，而且 `whisper_manager.cpp:117` 把 `language` 写死成了 `"en"`（ADR-0002） | 优先考虑 sherpa 流式 ASR（和 KWS 共用同一套 .so）；whisper.cpp 作为备选，需要重写 |
| §5 | “只做单关键词触发”“3 秒内继续说” | 措辞容易误解 | “每次命中只应一声，不支持连说和多轮对话；唤醒后等整句的超时由 `VoiceVM.idleTimeoutSec` 控制（默认 8 秒）” |
| `AudioCapture.java:21` | `kws_engine_jni.cpp` | 文件不存在 | 见 N-3 |

## 5. 审计中确认没有问题的地方

- 第 2 个提交修的三处都改对了：`const` 指针、float 采样、去掉 loop 末尾的 synchronized 以免死锁。
- JNI 符号解析：和已有的 `YibanPlatform.onVoiceResult` 用的是同一个 .so、同一个 ClassLoader，静态方法按名字导出就能被找到。
- `KwsEngine` 不加 `Q_OBJECT` 也能发基类信号。它放在 `qt_add_executable` 的源文件里，不在 `qt_add_qml_module` 的 SOURCES 里，这和 `speechsynthesizer` 的做法一致，不会有 moc 或链接问题。
- `GetShortArrayElements` 配合 `JNI_ABORT` 的用法正确：数组只读，不需要写回。
- 音源选 `VOICE_RECOGNITION`、用 `checkSelfPermission(RECORD_AUDIO)` 检查权限，都是合理的；清单里已经声明了 `RECORD_AUDIO`。
- 桌面构建和现有单测不受影响。
