#ifndef PS2_AUDIO_H
#define PS2_AUDIO_H

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

class PS2AudioBackend
{
public:
    struct AudioTelemetry
    {
        uint64_t framesMixed = 0;
        uint64_t nonZeroFrames = 0;
        uint64_t keyOnCount = 0;
        uint64_t keyOffCount = 0;
        uint64_t dmaBytes = 0;
        uint64_t autoDmaBytes = 0;
        uint32_t activeVoiceCount = 0;
        int32_t peakAbsPcm = 0;
        double rmsPcm = 0.0;
    };

    PS2AudioBackend();
    ~PS2AudioBackend();

    void onVagTransfer(const uint8_t *rdram, uint32_t srcAddr, uint32_t sizeBytes);
    void onVagTransferFromBuffer(const uint8_t *data, uint32_t sizeBytes, uint32_t keyAddr);
    void onSoundCommand(uint32_t sid, uint32_t rpcNum,
                        const uint8_t *sendBuf, uint32_t sendSize,
                        uint8_t *recvBuf, uint32_t recvSize);

    void writeSpu2Ram(uint32_t spuByteAddr, const uint8_t *data, uint32_t sizeBytes);
    void pushAutoDmaPcm(const uint8_t *data, uint32_t sizeBytes, bool secondCore);
    void writeSpu2Reg16(uint32_t regOffset, uint16_t value);
    void keyOnSpu2Voices(uint32_t voiceMask, bool secondCore);
    void keyOffSpu2Voices(uint32_t voiceMask, bool secondCore);
    [[nodiscard]] uint32_t spu2EndxMask(bool secondCore) const;
    void resetSpu2State();

    void mixFrames(int16_t *outStereoInterleaved, size_t frameCount);
    [[nodiscard]] AudioTelemetry telemetry() const;

    void play(uint32_t sampleAddr, float pitch = 1.0f, float volume = 1.0f,
              uint32_t voiceIndex = 0xFFFFFFFFu);
    void updateVoice(uint32_t voiceChannel, float pitch, float volume);
    void stop(uint32_t voiceId);
    void stopAll();
    void setAudioReady(bool ready);

private:
    struct DecodedSample
    {
        std::vector<int16_t> pcm;
        uint32_t sampleRate = 44100;
        uint16_t channels = 1;
    };

    struct Impl;
    std::unique_ptr<Impl> m_impl;
    bool m_audioReady = false;
    uint32_t m_mostRecentSampleKey = 0;
    std::vector<DecodedSample> m_loadOrderSamples;
    std::vector<uint32_t> m_loadOrderSampleKeys;
    std::unordered_map<uint32_t, DecodedSample> m_sampleBank;
    mutable std::mutex m_mutex;

    void startLegacyVoiceUnlocked(uint32_t sampleKey, const DecodedSample &sample,
                                  float pitch, float volume, uint32_t voiceChannel);
};

#endif
