// A clocked, stereo test PCM. Capture produces silence and playback is discarded.
// ALSA's built-in null PCM reports an unbounded channel count to PortAudio.
#include <alsa/asoundlib.h>
#include <alsa/pcm_external.h>
#include <stdint.h>
#include <sys/timerfd.h>
#include <unistd.h>

// Playback must poll as writable even before its first block starts the device.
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
    if (read(io->poll_fd, &ticks, sizeof ticks) != sizeof ticks)
        return current;
    if (! io->buffer_size || io->state != SND_PCM_STATE_RUNNING)
        return current;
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
    if (io->stream == SND_PCM_STREAM_CAPTURE)
        snd_pcm_areas_silence(areas, offset, io->channels, frames, io->format);
    return frames;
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
    snd_pcm_ioplug_t* io = calloc(1, sizeof *io);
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
    const unsigned access = SND_PCM_ACCESS_RW_NONINTERLEAVED;
    const unsigned format = SND_PCM_FORMAT_FLOAT_LE;
    if (snd_pcm_ioplug_set_param_list(io, SND_PCM_IOPLUG_HW_ACCESS, 1, &access) < 0
        || snd_pcm_ioplug_set_param_list(io, SND_PCM_IOPLUG_HW_FORMAT, 1, &format) < 0
        || snd_pcm_ioplug_set_param_minmax(io, SND_PCM_IOPLUG_HW_RATE, 48000, 48000) < 0
        || snd_pcm_ioplug_set_param_minmax(io, SND_PCM_IOPLUG_HW_CHANNELS, 2, 2) < 0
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
