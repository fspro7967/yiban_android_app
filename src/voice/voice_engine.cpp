#include "voice_engine.h"

#if defined(Q_OS_ANDROID)
#include "kws_engine.h"
#endif

VoiceEngine::VoiceEngine(QObject *parent)
    : QObject(parent)
{
}

VoiceEngine::~VoiceEngine() = default;

// 默认实现：这台设备上没有语音后端。子类覆盖成 true 才会真的开麦。
bool VoiceEngine::available() const
{
    return false;
}

QString VoiceEngine::wakeWord() const
{
    // 默认唤醒词；正式候选由用户在看护人后台指定（第二阶段 §11 待定第 3 条）
    return QStringLiteral("小伴小伴");
}

void VoiceEngine::prepare()
{
}

bool VoiceEngine::preparing() const
{
    return false;
}

bool VoiceEngine::startListening()
{
    return false;
}

void VoiceEngine::stopListening()
{
}

void VoiceEngine::listenUtterance(int)
{
}

void VoiceEngine::stopUtterance()
{
}

bool VoiceEngine::canRecognize() const
{
    return false;
}

void VoiceEngine::prepareRecognizer()
{
}

namespace {

// 还没接语音后端时的占位实现：不崩、不占麦克风，只是"听不见"。
// 不需要 Q_OBJECT —— 它不发自己的信号，只继承基类接口。
class NullEngine : public VoiceEngine
{
public:
    explicit NullEngine(QObject *parent = nullptr) : VoiceEngine(parent) {}
    ~NullEngine() override = default;
};

} // namespace

VoiceEngine *createVoiceEngine(QObject *parent)
{
#if defined(Q_OS_ANDROID)
    // 模型按需加载（审计 PR #18 B-2）：开关默认关闭，不在启动时就提取/加载 4.7 MB 模型。
    // VoiceVM 在用户打开开关时调 prepare()。
    return new KwsEngine(parent);
#else
    return new NullEngine(parent);
#endif
}
