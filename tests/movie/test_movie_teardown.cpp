// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Mateo M. Additional terms apply: see ADDITIONAL-TERMS.md.

/*
** Unless a case lets the buffers play, the fake OpenAL never reports a
** played buffer. Then the audio thread keeps the packets that it did
** not play in the queue until the movie ends.
*/

#include "harness.h"

#include "display/bitmap.h"
#include "display/graphics.h"
#include "display/movie.h"
#include "input/input.h"
#include "sharedstate.h"

#include <sanitizer/asan_interface.h>

#include <cstdlib>
#include <deque>
#include <map>
#include <mutex>
#include <vector>

struct THEORAPLAY_Decoder
{
    std::deque<THEORAPLAY_VideoFrame *> video;
    std::deque<THEORAPLAY_AudioPacket *> audio;
};

namespace {

/* The packets stay allocated until the case ends, so a second free
 * shows in the count, not as a crash. A freed packet is poisoned, so
 * a read after the free stops the run. */
std::mutex packetLock;
std::map<const THEORAPLAY_AudioPacket *, int> packetFrees;
std::vector<THEORAPLAY_AudioPacket *> packets;

THEORAPLAY_Decoder *nextDecoder = nullptr;
bool buffersPlay = false;
bool skipAfterFirstFrame = false;
int framesShown = 0;

THEORAPLAY_Decoder *makeDecoder(int videoFrames, int audioPackets, int packetFrames)
{
    THEORAPLAY_Decoder *decoder = new THEORAPLAY_Decoder;
    for (int i = 0; i < videoFrames; ++i) {
        THEORAPLAY_VideoFrame *frame = new THEORAPLAY_VideoFrame{};
        frame->fps = 30.0;
        frame->width = 4;
        frame->height = 4;
        frame->pixels = new unsigned char[4 * 4 * 4]{};
        decoder->video.push_back(frame);
    }
    for (int i = 0; i < audioPackets; ++i) {
        THEORAPLAY_AudioPacket *packet = new THEORAPLAY_AudioPacket{};
        packet->playms = i * 1000 * packetFrames / 44100;
        packet->channels = 2;
        packet->freq = 44100;
        packet->frames = packetFrames;
        packet->samples = new float[packetFrames * 2]{};
        decoder->audio.push_back(packet);
        packets.push_back(packet);
        packetFrees[packet] = 0;
    }
    return decoder;
}

void releasePackets()
{
    for (THEORAPLAY_AudioPacket *packet : packets) {
        ASAN_UNPOISON_MEMORY_REGION(packet, sizeof *packet);
        delete[] packet->samples;
        delete packet;
    }
    packets.clear();
    packetFrees.clear();
}

/* A packet of one second holds more samples than the three stream
 * buffers of the audio thread take, so no packet leaves the queue
 * while the buffers do not play. */
void playMovie(int videoFrames, int audioPackets, bool skip, int packetFrames = 44100)
{
    skipAfterFirstFrame = skip;
    framesShown = 0;

    nextDecoder = makeDecoder(videoFrames, audioPackets, packetFrames);

    Movie *movie = new Movie(skip);
    CHECK(movie->preparePlayback());
    movie->play(1.0f);
    CHECK(movie->audio == nullptr);
    delete movie;
}

void checkEachPacketFreedOnce()
{
    std::lock_guard<std::mutex> guard(packetLock);
    for (size_t i = 0; i < packets.size(); ++i)
        CHECK_EQ(1, packetFrees[packets[i]]);
}

} // namespace

/* --- Fake decoder --- */

extern "C" {

/* The movie gives an io that reads an empty SDL_RWops, so its close
 * function must not run. */
THEORAPLAY_Decoder *THEORAPLAY_startDecode(THEORAPLAY_Io *io, const unsigned int, THEORAPLAY_VideoFormat)
{
    free(io);
    return nextDecoder;
}

void THEORAPLAY_stopDecode(THEORAPLAY_Decoder *decoder)
{
    for (const THEORAPLAY_VideoFrame *frame : decoder->video)
        THEORAPLAY_freeVideo(frame);
    for (const THEORAPLAY_AudioPacket *packet : decoder->audio)
        THEORAPLAY_freeAudio(packet);
    delete decoder;
}

int THEORAPLAY_isDecoding(THEORAPLAY_Decoder *decoder)
{
    return !decoder->video.empty() || !decoder->audio.empty();
}

int THEORAPLAY_isInitialized(THEORAPLAY_Decoder *) { return 1; }
int THEORAPLAY_hasVideoStream(THEORAPLAY_Decoder *) { return 1; }
int THEORAPLAY_hasAudioStream(THEORAPLAY_Decoder *decoder) { return !decoder->audio.empty(); }

unsigned int THEORAPLAY_availableVideo(THEORAPLAY_Decoder *decoder)
{
    return (unsigned int) decoder->video.size();
}

const THEORAPLAY_AudioPacket *THEORAPLAY_getAudio(THEORAPLAY_Decoder *decoder)
{
    if (decoder->audio.empty())
        return nullptr;
    THEORAPLAY_AudioPacket *packet = decoder->audio.front();
    decoder->audio.pop_front();
    return packet;
}

void THEORAPLAY_freeAudio(const THEORAPLAY_AudioPacket *packet)
{
    std::lock_guard<std::mutex> guard(packetLock);
    ++packetFrees[packet];
    ASAN_POISON_MEMORY_REGION(packet, sizeof *packet);
}

const THEORAPLAY_VideoFrame *THEORAPLAY_getVideo(THEORAPLAY_Decoder *decoder)
{
    if (decoder->video.empty())
        return nullptr;
    THEORAPLAY_VideoFrame *frame = decoder->video.front();
    decoder->video.pop_front();
    return frame;
}

void THEORAPLAY_freeVideo(const THEORAPLAY_VideoFrame *frame)
{
    delete[] frame->pixels;
    delete frame;
}

/* --- Fake OpenAL --- */

void alGenSources(ALsizei n, ALuint *sources) AL_API_NOEXCEPT
{
    for (ALsizei i = 0; i < n; ++i)
        sources[i] = 1;
}

void alGenBuffers(ALsizei n, ALuint *buffers) AL_API_NOEXCEPT
{
    for (ALsizei i = 0; i < n; ++i)
        buffers[i] = (ALuint) i + 1;
}

void alDeleteSources(ALsizei, const ALuint *) AL_API_NOEXCEPT {}
void alDeleteBuffers(ALsizei, const ALuint *) AL_API_NOEXCEPT {}
void alSourcef(ALuint, ALenum, ALfloat) AL_API_NOEXCEPT {}
void alBufferData(ALuint, ALenum, const ALvoid *, ALsizei, ALsizei) AL_API_NOEXCEPT {}
void alSourceQueueBuffers(ALuint, ALsizei, const ALuint *) AL_API_NOEXCEPT {}
void alSourceUnqueueBuffers(ALuint, ALsizei, ALuint *) AL_API_NOEXCEPT {}
void alSourcePlay(ALuint) AL_API_NOEXCEPT {}
void alSourceStop(ALuint) AL_API_NOEXCEPT {}

void alGetSourcei(ALuint, ALenum param, ALint *value) AL_API_NOEXCEPT
{
    if (param == AL_SOURCE_STATE)
        *value = AL_PLAYING;
    else
        *value = buffersPlay ? 1 : 0;
}

} // extern "C"

/* --- Fake engine objects --- */

SharedState *SharedState::instance = reinterpret_cast<SharedState *>(&SharedState::instance);

Graphics &SharedState::graphics() const { return *reinterpret_cast<Graphics *>(instance); }
Input &SharedState::input() const { return *reinterpret_cast<Input *>(instance); }

bool Graphics::updateMovieInput(Movie *) { return false; }
void Graphics::update(bool) { ++framesShown; }
void Graphics::addDisposable(Disposable *) {}
void Graphics::remDisposable(Disposable *) {}

void Input::update() {}
bool Input::isTriggered(int) { return skipAfterFirstFrame && framesShown > 0; }

Bitmap::Bitmap(int, int, bool) {}
Bitmap::~Bitmap() {}
void Bitmap::releaseResources() {}
void Bitmap::replaceRaw(void *, int) {}

/* --- Cases --- */

TEST(movie_skip_with_one_audio_packet_frees_it_once)
{
    playMovie(40, 1, true);
    checkEachPacketFreedOnce();
    releasePackets();
}

TEST(movie_skip_with_two_audio_packets_frees_each_once)
{
    playMovie(40, 2, true);
    checkEachPacketFreedOnce();
    releasePackets();
}

TEST(movie_end_with_many_queued_packets_frees_each_once)
{
    playMovie(3, 5, false);
    checkEachPacketFreedOnce();
    releasePackets();
}

/* The audio thread frees the packets that it plays, so the teardown
 * and the thread must not both use the queue. */
TEST(movie_skip_while_the_audio_plays_frees_each_packet_once)
{
    buffersPlay = true;
    for (int i = 0; i < 50; ++i) {
        playMovie(3 + i % 5, 200 + i, i % 2 == 0, 300);
        checkEachPacketFreedOnce();
        releasePackets();
    }
    buffersPlay = false;
}
