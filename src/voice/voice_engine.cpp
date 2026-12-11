#include "voice_engine.h"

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

void VoiceEngine::startListening()
{
}

void VoiceEngine::stopListening()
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
    return new NullEngine(parent);
}
