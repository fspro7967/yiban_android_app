// 试听对比：在手机上用 App 同一个 sherpa 库，把同几句话用不同模型各合成一遍。
// 由 run.sh 编译、推送、执行。用法：tts_compare <工作目录>
//
// 输出 <工作目录>/out/<声音>_<句号>.wav 和 out/results.tsv。
// asr 列是 App 的本机识别模型把合成结果再听写一遍，只用来提示"哪句可能念糊了"。
#include "sherpa-onnx/c-api/c-api.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <sys/stat.h>
#include <vector>

using Clock = std::chrono::steady_clock;

namespace {

std::string g_root;
constexpr float kSpeed = 0.9f;      // App 默认语速
constexpr int kThreads = 2;         // 与 src/speechsynthesizer.cpp 一致

struct Voice {
    std::string id;
    std::string model;      // 哪个模型，同一个模型只加载一次
    int sid;
    bool alarmText;         // 用 TtsText::forOfflineVoice 处理过的文本
};

const std::vector<Voice> kVoices = {
    { "matcha",     "matcha",           0,  true  },
    { "old-chat",   "aishell3-default", 0,  false },
    { "old-alarm",  "aishell3-app",     34, false },
    { "kokoro-f1",  "kokoro",           3,  false },
    { "kokoro-f2",  "kokoro",           20, false },
    { "kokoro-m1",  "kokoro",           58, false },
    { "kokoro-m2",  "kokoro",           70, false },
};

bool exists(const std::string &p)
{
    struct stat st;
    return stat(p.c_str(), &st) == 0;
}

std::vector<std::string> readLines(const std::string &path)
{
    std::vector<std::string> lines;
    std::ifstream in(path);
    for (std::string l; std::getline(in, l);) {
        if (!l.empty() && l.back() == '\r')
            l.pop_back();
        if (!l.empty())
            lines.push_back(l);
    }
    return lines;
}

// 缺文件时 sherpa 可能直接退出进程，先逐个查
bool haveAll(const std::string &dir, const std::vector<std::string> &files)
{
    for (const auto &f : files) {
        if (!exists(dir + "/" + f)) {
            fprintf(stderr, "跳过：缺 %s/%s\n", dir.c_str(), f.c_str());
            return false;
        }
    }
    return true;
}

const SherpaOnnxOfflineTts *load(const std::string &name)
{
    SherpaOnnxOfflineTtsConfig c;
    std::memset(&c, 0, sizeof(c));
    c.model.num_threads = kThreads;
    c.model.provider = "cpu";
    c.max_num_sentences = 1;
    c.silence_scale = 0.2f;
    std::string fst;

    if (name.rfind("aishell3", 0) == 0) {
        const std::string d = g_root + "/models/aishell3";
        if (!haveAll(d, { "model.onnx", "lexicon.txt", "tokens.txt", "phone.fst", "date.fst", "number.fst" }))
            return nullptr;
        const std::string m = d + "/model.onnx", l = d + "/lexicon.txt", t = d + "/tokens.txt";
        fst = d + "/phone.fst," + d + "/date.fst," + d + "/number.fst";
        c.model.vits.model = m.c_str();
        c.model.vits.lexicon = l.c_str();
        c.model.vits.tokens = t.c_str();
        const bool app = name == "aishell3-app";
        c.model.vits.noise_scale = app ? 0.333f : 0.667f;
        c.model.vits.noise_scale_w = app ? 0.333f : 0.8f;
        c.model.vits.length_scale = 1.0f;
        c.rule_fsts = fst.c_str();
        return SherpaOnnxCreateOfflineTts(&c);
    }
    if (name == "matcha") {
        const std::string d = g_root + "/models/matcha";
        const std::string v = d + "/vocos-22khz-univ.onnx";
        if (!haveAll(d, { "model-steps-3.onnx", "vocos-22khz-univ.onnx", "lexicon.txt", "tokens.txt",
                          "phone.fst", "date.fst", "number.fst" }))
            return nullptr;
        const std::string m = d + "/model-steps-3.onnx", l = d + "/lexicon.txt", t = d + "/tokens.txt";
        fst = d + "/phone.fst," + d + "/date.fst," + d + "/number.fst";
        c.model.matcha.acoustic_model = m.c_str();
        c.model.matcha.vocoder = v.c_str();
        c.model.matcha.lexicon = l.c_str();
        c.model.matcha.tokens = t.c_str();
        c.model.matcha.noise_scale = 0.667f;
        c.model.matcha.length_scale = 1.0f;
        c.rule_fsts = fst.c_str();
        return SherpaOnnxCreateOfflineTts(&c);
    }
    if (name == "kokoro") {
        const std::string d = g_root + "/models/kokoro-int8-multi-lang-v1_1";
        if (!haveAll(d, { "model.int8.onnx", "voices.bin", "tokens.txt", "lexicon-zh.txt", "lexicon-us-en.txt",
                          "espeak-ng-data", "phone-zh.fst", "date-zh.fst", "number-zh.fst" }))
            return nullptr;
        const std::string m = d + "/model.int8.onnx", v = d + "/voices.bin", t = d + "/tokens.txt";
        const std::string e = d + "/espeak-ng-data";
        const std::string l = d + "/lexicon-us-en.txt," + d + "/lexicon-zh.txt";
        fst = d + "/phone-zh.fst," + d + "/date-zh.fst," + d + "/number-zh.fst";
        c.model.kokoro.model = m.c_str();
        c.model.kokoro.voices = v.c_str();
        c.model.kokoro.tokens = t.c_str();
        c.model.kokoro.data_dir = e.c_str();
        c.model.kokoro.lexicon = l.c_str();
        c.model.kokoro.length_scale = 1.0f;
        c.rule_fsts = fst.c_str();
        return SherpaOnnxCreateOfflineTts(&c);
    }
    return nullptr;
}

const SherpaOnnxGeneratedAudio *speak(const SherpaOnnxOfflineTts *tts, const std::string &text, int sid)
{
    SherpaOnnxGenerationConfig g;
    std::memset(&g, 0, sizeof(g));
    g.speed = kSpeed;
    g.silence_scale = 0.2f;
    g.sid = sid;
    return SherpaOnnxOfflineTtsGenerateWithConfig(tts, text.c_str(), &g, nullptr, nullptr);
}

std::string transcribe(const SherpaOnnxOfflineRecognizer *asr, const SherpaOnnxGeneratedAudio *a)
{
    if (!asr)
        return "-";
    // 前面垫 0.2 秒静音，和 src/voice/local_asr.cpp 一样，否则会漏第一个字
    std::vector<float> pcm(a->sample_rate / 5, 0.0f);
    pcm.insert(pcm.end(), a->samples, a->samples + a->n);
    const SherpaOnnxOfflineStream *s = SherpaOnnxCreateOfflineStream(asr);
    SherpaOnnxAcceptWaveformOffline(s, a->sample_rate, pcm.data(), int32_t(pcm.size()));
    SherpaOnnxDecodeOfflineStream(asr, s);
    std::string text = "-";
    if (const auto *r = SherpaOnnxGetOfflineStreamResult(s)) {
        text = r->text;
        SherpaOnnxDestroyOfflineRecognizerResult(r);
    }
    SherpaOnnxDestroyOfflineStream(s);
    return text;
}

double msSince(Clock::time_point t)
{
    return std::chrono::duration<double, std::milli>(Clock::now() - t).count();
}

} // namespace

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "用法: tts_compare <工作目录>\n");
        return 2;
    }
    g_root = argv[1];
    const auto plain = readLines(g_root + "/sentences.txt");
    const auto alarm = readLines(g_root + "/sentences_alarm.txt");
    if (plain.empty() || plain.size() != alarm.size()) {
        fprintf(stderr, "sentences.txt 和 sentences_alarm.txt 行数对不上\n");
        return 2;
    }

    const std::string asrModel = g_root + "/models/asr/model.int8.onnx";
    const std::string asrTokens = g_root + "/models/asr/tokens.txt";
    const SherpaOnnxOfflineRecognizer *asr = nullptr;
    if (exists(asrModel) && exists(asrTokens)) {
        SherpaOnnxOfflineRecognizerConfig rc;
        std::memset(&rc, 0, sizeof(rc));
        rc.feat_config.sample_rate = 16000;
        rc.feat_config.feature_dim = 80;
        rc.model_config.zipformer_ctc.model = asrModel.c_str();
        rc.model_config.tokens = asrTokens.c_str();
        rc.model_config.num_threads = 2;
        rc.model_config.provider = "cpu";
        rc.decoding_method = "greedy_search";
        asr = SherpaOnnxCreateOfflineRecognizer(&rc);
    }

    FILE *tsv = fopen((g_root + "/out/results.tsv").c_str(), "w");
    if (!tsv) {
        fprintf(stderr, "写不了 out/results.tsv\n");
        return 1;
    }
    fprintf(tsv, "voice\tsentence\tsample_rate\taudio_s\tsynth_ms\tasr\n");

    int made = 0;
    std::string loaded;
    const SherpaOnnxOfflineTts *tts = nullptr;
    for (const Voice &v : kVoices) {
        if (v.model != loaded) {
            if (tts)
                SherpaOnnxDestroyOfflineTts(tts);
            const auto t0 = Clock::now();
            tts = load(v.model);
            loaded = v.model;
            if (tts) {
                printf("%s: 加载 %.0f ms，%d Hz，%d 个发音人\n", v.model.c_str(), msSince(t0),
                       SherpaOnnxOfflineTtsSampleRate(tts), SherpaOnnxOfflineTtsNumSpeakers(tts));
                // 第一次合成偏慢，先热身，不计入耗时
                if (const auto *w = speak(tts, "你好。", v.sid))
                    SherpaOnnxDestroyOfflineTtsGeneratedAudio(w);
            }
        }
        if (!tts)
            continue;
        if (v.sid >= SherpaOnnxOfflineTtsNumSpeakers(tts) && v.sid != 0) {
            fprintf(stderr, "跳过 %s：没有 %d 号发音人\n", v.id.c_str(), v.sid);
            continue;
        }
        for (size_t i = 0; i < plain.size(); ++i) {
            const auto t0 = Clock::now();
            const auto *a = speak(tts, v.alarmText ? alarm[i] : plain[i], v.sid);
            const double ms = msSince(t0);
            if (!a || a->n <= 0) {
                fprintf(stderr, "%s 第 %zu 句合成失败\n", v.id.c_str(), i + 1);
                if (a)
                    SherpaOnnxDestroyOfflineTtsGeneratedAudio(a);
                continue;
            }
            const std::string wav = g_root + "/out/" + v.id + "_" + std::to_string(i + 1) + ".wav";
            if (SherpaOnnxWriteWave(a->samples, a->n, a->sample_rate, wav.c_str()))
                ++made;
            fprintf(tsv, "%s\t%zu\t%d\t%.2f\t%.0f\t%s\n", v.id.c_str(), i + 1, a->sample_rate,
                    double(a->n) / a->sample_rate, ms, transcribe(asr, a).c_str());
            fflush(tsv);
            SherpaOnnxDestroyOfflineTtsGeneratedAudio(a);
        }
        printf("%s 完成\n", v.id.c_str());
    }
    if (tts)
        SherpaOnnxDestroyOfflineTts(tts);
    if (asr)
        SherpaOnnxDestroyOfflineRecognizer(asr);
    fclose(tsv);
    return made > 0 ? 0 : 1;
}
