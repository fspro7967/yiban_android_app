#include "utterance_gate.h"

void UtteranceGate::begin(int noSpeechMs)
{
    *this = UtteranceGate();
    m_noSpeechMs = noSpeechMs;
    m_over = false;
}

UtteranceGate::Event UtteranceGate::feed(bool speech, int chunkMs)
{
    if (m_over)
        return Event::None;
    if (!m_started) {
        if (speech) {
            m_started = true;
            return Event::Started;
        }
        m_waitedMs += chunkMs;
        m_over = m_waitedMs >= m_noSpeechMs;
        return m_over ? Event::NoSpeech : Event::None;
    }
    m_speechMs += chunkMs;
    m_silenceMs = speech ? 0 : m_silenceMs + chunkMs;
    m_over = m_silenceMs >= kTrailingSilenceMs || m_speechMs >= kMaxSpeechMs;
    return m_over ? Event::Done : Event::None;
}
