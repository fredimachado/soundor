// Clocked PCMs: packed stereo and a 2-in/6-out USB-style duplex interface.
#include <alsa/asoundlib.h>
#include <alsa/pcm_external.h>
#include <stdint.h>
#include <string.h>
#include <sys/timerfd.h>
#include <unistd.h>

struct test_pcm
{
    snd_pcm_ioplug_t io;
    unsigned transfers;
    int wide;
    int expect_silence;
    int split;
};
static int start_pcm(snd_pcm_ioplug_t* io)
{
    const long period = (long)(io->period_size * 1000000000ULL / io->rate);
    const struct itimerspec timer = { { 0, period }, { 0, period } };
    return timerfd_settime(io->poll_fd, 0, &timer, NULL);
}

static int stop_pcm(snd_pcm_ioplug_t* io)
{
    const struct itimerspec timer = { 0 };
    return timerfd_settime(io->poll_fd, 0, &timer, NULL);
}

static snd_pcm_sframes_t position(snd_pcm_ioplug_t* io)
{
    uint64_t ticks = 0;
    const snd_pcm_uframes_t current = io->buffer_size ? io->hw_ptr % io->buffer_size : 0;
    struct test_pcm* test = (struct test_pcm*)io;
    // A USB packet can arrive before a whole capture period is available.
    if (test->wide && io->stream == SND_PCM_STREAM_CAPTURE && io->state == SND_PCM_STATE_RUNNING && ! test->split)
    {
        test->split = 1;
        return io->period_size / 2;
    }
    if (read(io->poll_fd, &ticks, sizeof ticks) != sizeof ticks)
        return current;
    if (! io->buffer_size || io->state != SND_PCM_STATE_RUNNING)
        return current;
    if (test->split == 1)
    {
        test->split = 2;
        return io->period_size % io->buffer_size;
    }
    return (current + io->period_size) % io->buffer_size;
}

static int events(snd_pcm_ioplug_t* io, struct pollfd* descriptors, unsigned count, unsigned short* revents)
{
    if (count != 1)
        return -EINVAL;
    *revents = descriptors[0].revents;
    if (io->stream == SND_PCM_STREAM_PLAYBACK && (*revents & POLLIN))
        *revents = POLLOUT;
    return 0;
}

static snd_pcm_sframes_t transfer(snd_pcm_ioplug_t* io, const snd_pcm_channel_area_t* areas, snd_pcm_uframes_t offset,
                                  snd_pcm_uframes_t frames)
{
    struct test_pcm* test = (struct test_pcm*)io;
    if (test->wide && io->stream == SND_PCM_STREAM_PLAYBACK)
    {
        // Fail the first prime, before any normal capture/read cycle.
        if (! test->transfers)
        {
            ++test->transfers;
            return -EPIPE;
        }
        const int32_t* data = (const int32_t*)areas[0].addr + offset * 6;
        for (snd_pcm_uframes_t i = 0; i < frames; ++i)
            for (unsigned c = test->expect_silence ? 0 : 2; c < 6; ++c)
                if (data[i * 6 + c] != 0)
                    return -EIO;
    }
    if (++test->transfers == (io->stream == SND_PCM_STREAM_CAPTURE ? 12U : 26U))
        return -EPIPE;
    if (io->stream == SND_PCM_STREAM_CAPTURE)
    {
        if (test->wide)
        {
            if (test->split == 1)
                return -EIO; // The host consumed the partial packet before the wakeup.
            int32_t* dest = (int32_t*)areas[0].addr + offset * 2;
            for (snd_pcm_uframes_t i = 0; i < frames; ++i)
            {
                dest[i * 2] = 0x20000000;
                dest[i * 2 + 1] = -0x40000000;
            }
            return (snd_pcm_sframes_t)frames;
        }
        // A packed 24-bit stereo signal at +0.25 and -0.5. Force short reads
        // and writes to exercise the transport's partial transfer loop.
        const unsigned char pair[] = { 0, 0, 0x20, 0, 0, 0xc0 };
        unsigned char* dest = (unsigned char*)areas[0].addr + offset * 6;
        for (snd_pcm_uframes_t i = 0; i < frames; ++i)
            memcpy(dest + i * 6, pair, sizeof pair);
    }
    // Inject xruns at a block boundary first. ALSA can mask an EPIPE
    // after a partial transfer by returning the successful frame count.
    return test->transfers > 32 && frames > 80 ? 80 : (snd_pcm_sframes_t)frames;
}

static int close_pcm(snd_pcm_ioplug_t* io)
{
    close(io->poll_fd);
    free(io);
    return 0;
}

static const snd_pcm_ioplug_callback_t callbacks = { .prepare = start_pcm,
                                                     .start = start_pcm,
                                                     .stop = stop_pcm,
                                                     .pointer = position,
                                                     .transfer = transfer,
                                                     .close = close_pcm,
                                                     .poll_revents = events };

SND_PCM_PLUGIN_DEFINE_FUNC(soundor_test)
{
    snd_pcm_ioplug_t* io = calloc(1, sizeof(struct test_pcm));
    if (! io)
        return -ENOMEM;
    io->version = SND_PCM_IOPLUG_VERSION;
    io->name = "Soundor test";
    io->callback = &callbacks;
    io->poll_events = POLLIN;
    io->poll_fd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    if (io->poll_fd < 0)
    {
        int error = -errno;
        free(io);
        return error;
    }
    int result = snd_pcm_ioplug_create(io, name, stream, mode);
    if (result < 0)
    {
        close_pcm(io);
        return result;
    }
    const unsigned access = SND_PCM_ACCESS_RW_INTERLEAVED;
    const int wide = strcmp(name, "soundor_usb") == 0;
    ((struct test_pcm*)io)->wide = wide;
    ((struct test_pcm*)io)->expect_silence = getenv("SOUNDOR_TEST_EXPECT_SILENCE") != NULL;
    const unsigned format = wide ? SND_PCM_FORMAT_S32_LE : SND_PCM_FORMAT_S24_3LE;
    // Only USB supports 44.1 kHz in both directions. 96 kHz is capture-only.
    const unsigned rates[] = { 44100, 48000, 96000 };
    const unsigned rate_count = wide && stream == SND_PCM_STREAM_CAPTURE ? 3 : 2;
    const unsigned first_rate = ! wide && stream == SND_PCM_STREAM_CAPTURE ? 1 : 0;
    const unsigned channels = wide && stream == SND_PCM_STREAM_PLAYBACK ? 6 : 2;
    if (snd_pcm_ioplug_set_param_list(io, SND_PCM_IOPLUG_HW_ACCESS, 1, &access) < 0
        || snd_pcm_ioplug_set_param_list(io, SND_PCM_IOPLUG_HW_FORMAT, 1, &format) < 0
        || snd_pcm_ioplug_set_param_list(io, SND_PCM_IOPLUG_HW_RATE, rate_count - first_rate, rates + first_rate) < 0
        || snd_pcm_ioplug_set_param_minmax(io, SND_PCM_IOPLUG_HW_CHANNELS, channels, channels) < 0
        || snd_pcm_ioplug_set_param_minmax(io, SND_PCM_IOPLUG_HW_PERIOD_BYTES, 128, 32768) < 0
        || snd_pcm_ioplug_set_param_minmax(io, SND_PCM_IOPLUG_HW_PERIODS, 2, 8) < 0)
    {
        snd_pcm_ioplug_delete(io);
        return -EINVAL;
    }
    *pcmp = io->pcm;
    return 0;
}
SND_PCM_PLUGIN_SYMBOL(soundor_test);
