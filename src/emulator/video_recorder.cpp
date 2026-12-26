// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Video recording through an external ffmpeg, source

#include "video_recorder.h"

#include "platform/host_dir.h"

#include <cstring>

namespace {

//Pictures waiting for ffmpeg. Copies of one picture take no room, so this is
//reached only when ffmpeg encodes slower than the pictures change
const size_t QUEUE_LIMIT = 256u * 1024 * 1024;

//"dir/name.mp4" -> "dir/name" + suffix
std::string with_suffix(const std::string &file, const std::string &suffix)
{
    const size_t slash = file.find_last_of("/\\");
    const size_t dot = file.find_last_of('.');
    const std::string stem = (dot != std::string::npos && (slash == std::string::npos || dot > slash))
                             ? file.substr(0, dot) : file;
    return stem + suffix;
}

void put32(FILE * f, uint32_t v)
{
    const unsigned char b[4] = {(unsigned char)v, (unsigned char)(v >> 8), (unsigned char)(v >> 16), (unsigned char)(v >> 24)};
    fwrite(b, 1, 4, f);
}

bool little_endian()
{
    const uint16_t one = 1;
    return *reinterpret_cast<const unsigned char*>(&one) == 1;
}

void put16(FILE * f, uint16_t v)
{
    const unsigned char b[2] = {(unsigned char)v, (unsigned char)(v >> 8)};
    fwrite(b, 1, 2, f);
}

//16-bit mono PCM; the sizes are written again when the file is closed
void write_wav_header(FILE * f, unsigned int rate, uint32_t data_bytes)
{
    fwrite("RIFF", 1, 4, f); put32(f, 36 + data_bytes); fwrite("WAVE", 1, 4, f);
    fwrite("fmt ", 1, 4, f); put32(f, 16); put16(f, 1); put16(f, 1);
    put32(f, rate); put32(f, rate * 2); put16(f, 2); put16(f, 16);
    fwrite("data", 1, 4, f); put32(f, data_bytes);
}

} // namespace

VideoRecorder::VideoRecorder() : m_state(IDLE), m_frames_written(0)
{
}

VideoRecorder::~VideoRecorder()
{
    {
        compat_lock_guard lock(m_mutex);
        if (m_state.load() == RECORDING) {
            m_stopping = true;
            m_state = FINISHING;
        }
    }
    join();
}

const char * VideoRecorder::extension(int codec)
{
    switch (codec) {
        case VIDEO_CODEC_ZMBV:   return ".avi";
        case VIDEO_CODEC_PRORES: return ".mov";
        default:                 return ".mp4";
    }
}

const char * VideoRecorder::codec_name(int codec)
{
    switch (codec) {
        case VIDEO_CODEC_ZMBV:   return "zmbv";
        case VIDEO_CODEC_H265:   return "h265";
        case VIDEO_CODEC_PRORES: return "prores";
        default:                 return "h264";
    }
}

int VideoRecorder::codec_by_name(const std::string &name)
{
    if (name == "zmbv") return VIDEO_CODEC_ZMBV;
    if (name == "h265") return VIDEO_CODEC_H265;
    if (name == "prores") return VIDEO_CODEC_PRORES;
    return VIDEO_CODEC_H264;
}

void VideoRecorder::join()
{
#if USE_QT_THREADING
    if (m_thread) {
        m_thread->join();
        delete m_thread;
        m_thread = nullptr;
    }
#else
    if (m_thread.joinable()) m_thread.join();
#endif
}

bool VideoRecorder::start(const VideoSettings &s, uint64_t clock_freq, std::string &error)
{
    if (m_state.load() == RECORDING || m_state.load() == FINISHING) {
        error = "A recording is already running";
        return false;
    }
    join();
    if (s.ffmpeg.empty()) {
        error = "ffmpeg is not found";
        return false;
    }
    if (clock_freq == 0 || s.fps_num == 0 || s.fps_den == 0) {
        error = "No machine is running";
        return false;
    }

    compat_lock_guard lock(m_mutex);
    m_settings = s;
    m_clock_freq = clock_freq;
    m_started = false;
    m_start = 0;
    m_due = 0;
    m_width = m_height = 0;
    m_last.reset();
    m_queue.clear();
    m_queued_bytes = 0;
    m_stopping = false;
    m_message.clear();
    m_video_file = with_suffix(s.file, std::string(".video") + extension(s.codec));
    m_audio_file = with_suffix(s.file, ".audio.wav");
    m_audio = nullptr;
    m_audio_rate = 0;
    m_audio_samples = 0;
    m_process_started = false;
    m_aborted = false;
    m_frames_written = 0;
    if (!s.log_file.empty()) host_remove_file(s.log_file);
    //The size known beforehand: ffmpeg starts here, on the caller's thread.
    //With the first picture it started on the thread of the frame hook, the
    //emulation thread, which the tens of milliseconds of a process start
    //held up: the machine caught up in a burst and the window jerked
    if (s.width != 0 && s.height != 0) {
        m_width = s.width;
        m_height = s.height;
        if (!launch(error)) return false;
    }
    m_state = RECORDING;

#if USE_QT_THREADING
    m_thread = EmuThread::create([this]() { worker(); });
#else
    m_thread = std::thread([this]() { worker(); });
#endif
    return true;
}

void VideoRecorder::set_start(uint64_t clock)
{
    compat_lock_guard lock(m_mutex);
    m_start = clock;
    m_started = true;
}

bool VideoRecorder::launch(std::string &error)
{
    const VideoSettings &s = m_settings;
    std::vector<std::string> a;
    a.push_back(s.ffmpeg);
    a.push_back("-hide_banner");
    a.push_back("-nostdin");    //The input is the picture; ffmpeg must not take it for keys
    a.push_back("-loglevel"); a.push_back("error");
    a.push_back("-y");
    a.push_back("-f"); a.push_back("rawvideo");
    a.push_back("-pix_fmt"); a.push_back("rgba");
    a.push_back("-s"); a.push_back(std::to_string(m_width) + "x" + std::to_string(m_height));
    a.push_back("-framerate");
    a.push_back(s.fps_den == 1 ? std::to_string(s.fps_num)
                               : std::to_string(s.fps_num) + "/" + std::to_string(s.fps_den));
    a.push_back("-i"); a.push_back("pipe:0");

    //4:2:0 colour halves the resolution of the colour both ways, which smears
    //a picture of a few hundred machine pixels; enlarged by a whole number
    //without smoothing it keeps its pixels
    const bool yuv420 = s.codec == VIDEO_CODEC_H264 || s.codec == VIDEO_CODEC_H265;
    std::vector<std::string> filters;
    if (s.scale_x > 0 && s.scale_y > 0) {
        if (s.scale_x > 1 || s.scale_y > 1)
            filters.push_back("scale=iw*" + std::to_string(s.scale_x) + ":ih*" + std::to_string(s.scale_y)
                              + ":flags=neighbor");
    } else if (yuv420 && s.upscale && m_height > 0 && m_height < 480) {
        const unsigned int k = (480 + m_height - 1) / m_height;
        filters.push_back("scale=iw*" + std::to_string(k) + ":ih*" + std::to_string(k) + ":flags=neighbor");
    }
    if (s.codec != VIDEO_CODEC_ZMBV)
        filters.push_back("pad=ceil(iw/2)*2:ceil(ih/2)*2");
    if (s.sar > 0 && (s.sar < 0.999 || s.sar > 1.001))
        filters.push_back("setsar=" + std::to_string((int)(s.sar * 10000 + 0.5)) + "/10000");
    if (!filters.empty()) {
        std::string vf;
        for (size_t i = 0; i < filters.size(); i++) vf += (i ? "," : "") + filters[i];
        a.push_back("-vf"); a.push_back(vf);
    }

    switch (s.codec) {
        case VIDEO_CODEC_ZMBV:
            a.push_back("-c:v"); a.push_back("zmbv");
            a.push_back("-pix_fmt"); a.push_back("bgr0");
            break;
        case VIDEO_CODEC_H265:
            a.push_back("-c:v"); a.push_back("libx265");
            a.push_back("-preset"); a.push_back("fast");
            a.push_back("-crf"); a.push_back("20");
            a.push_back("-pix_fmt"); a.push_back("yuv420p");
            a.push_back("-tag:v"); a.push_back("hvc1");
            a.push_back("-x265-params"); a.push_back("log-level=error");
            break;
        case VIDEO_CODEC_PRORES:
            a.push_back("-c:v"); a.push_back("prores_ks");
            a.push_back("-profile:v"); a.push_back("3");
            a.push_back("-pix_fmt"); a.push_back("yuv422p10le");
            break;
        default:
            a.push_back("-c:v"); a.push_back("libx264");
            a.push_back("-preset"); a.push_back("veryfast");
            a.push_back("-crf"); a.push_back("18");
            a.push_back("-pix_fmt"); a.push_back("yuv420p");
            break;
    }
    a.push_back(m_video_file);

    if (!m_process.start(a, s.log_file, true, error)) return false;
    m_process_started = true;
    return true;
}

//Under the lock. The first picture fixes the size and starts ffmpeg; null
//when that failed
std::shared_ptr<std::vector<uint8_t> > VideoRecorder::make_picture(const uint8_t * rgba, unsigned int w, unsigned int h, bool bottom_up)
{
    if (m_width == 0) {
        m_width = w;
        m_height = h;
        std::string error;
        if (!launch(error)) {
            m_message = error;
            m_stopping = true;
            m_state = FAILED;
            return std::shared_ptr<std::vector<uint8_t> >();
        }
    }

    std::shared_ptr<std::vector<uint8_t> > p(new std::vector<uint8_t>((size_t)m_width * m_height * 4));
    const uint32_t * in = reinterpret_cast<const uint32_t*>(rgba);
    uint32_t * out = reinterpret_cast<uint32_t*>(p->data());
    if (w == m_width && h == m_height) {
        if (!bottom_up) memcpy(p->data(), rgba, p->size());
        else
            for (unsigned int y = 0; y < h; y++)
                memcpy(out + (size_t)y * w, in + (size_t)(h - 1 - y) * w, (size_t)w * 4);
    } else {
        //Another video mode, another window size: the size of the video stays,
        //the picture is fitted into it pixel by pixel
        for (unsigned int y = 0; y < m_height; y++) {
            unsigned int sy = (unsigned int)((uint64_t)y * h / m_height);
            if (bottom_up) sy = h - 1 - sy;
            const uint32_t * row = in + (size_t)sy * w;
            for (unsigned int x = 0; x < m_width; x++)
                *out++ = row[(uint64_t)x * w / m_width];
        }
    }
    return p;
}

void VideoRecorder::set_frame(const uint8_t * rgba, unsigned int w, unsigned int h, bool bottom_up)
{
    if (rgba == nullptr || w == 0 || h == 0) return;
    if (m_state.load() != RECORDING) return;

    compat_lock_guard lock(m_mutex);
    if (m_state.load() != RECORDING || m_stopping || m_settings.frame_locked) return;

    std::shared_ptr<std::vector<uint8_t> > p = make_picture(rgba, w, h, bottom_up);
    if (p) m_last = p;
}

void VideoRecorder::push_frame(const uint8_t * rgba, unsigned int w, unsigned int h)
{
    if (rgba == nullptr || w == 0 || h == 0) return;
    if (m_state.load() != RECORDING) return;

    compat_lock_guard lock(m_mutex);
    if (m_state.load() != RECORDING || m_stopping || !m_settings.frame_locked || !m_started) return;

    //Far behind: the frame still counts, as a copy of the last picture
    if (!m_last || m_queued_bytes <= 2 * QUEUE_LIMIT) {
        std::shared_ptr<std::vector<uint8_t> > p = make_picture(rgba, w, h, false);
        if (!p) return;
        //A picture that has not changed is written as another copy of the last
        if (!m_last || *p != *m_last) m_last = p;
    }
    queue_last(1);
}

void VideoRecorder::queue_due(uint64_t clock)
{
    if (m_settings.frame_locked) return;
    if (!m_started || !m_last || clock < m_start) return;
    const uint64_t due = (clock - m_start) * m_settings.fps_num / (m_clock_freq * m_settings.fps_den) + 1;
    if (due <= m_due) return;
    queue_last(due - m_due);
    m_due = due;
}

//Under the lock: the last picture, count more times
void VideoRecorder::queue_last(uint64_t count)
{
    if (!m_last || count == 0) return;
    if (!m_queue.empty() && m_queue.back().pixels == m_last) {
        m_queue.back().count += count;
        return;
    }
    Frame f;
    f.pixels = m_last;
    f.count = count;
    m_queue.push_back(f);
    m_queued_bytes += m_last->size();
}

void VideoRecorder::advance(uint64_t clock)
{
    if (m_state.load() != RECORDING) return;
    m_mutex.lock();
    if (m_stopping) { m_mutex.unlock(); return; }
    queue_due(clock);
    //Waiting here holds back only the screen: the machine runs on, and the
    //frames it passes meanwhile become copies of the next picture
    while (m_queued_bytes > QUEUE_LIMIT && m_queue.size() > 2 && !m_stopping) {
        m_mutex.unlock();
        compat_sleep_ms(2);
        m_mutex.lock();
    }
    m_mutex.unlock();
}

void VideoRecorder::add_audio(const int16_t * samples, size_t count, unsigned int rate)
{
    if (count == 0 || rate == 0) return;
    compat_lock_guard lock(m_mutex);
    if (m_state.load() != RECORDING || m_stopping) return;
    if (m_audio == nullptr) {
        if (m_audio_rate != 0) return;     //It could not be opened
        m_audio_rate = rate;
        m_audio = host_fopen(m_audio_file, "wb");
        if (m_audio == nullptr) return;
        write_wav_header(m_audio, rate, 0);
    }
    if (rate != m_audio_rate) return;
    if (little_endian()) fwrite(samples, 2, count, m_audio);
    else for (size_t i = 0; i < count; i++) put16(m_audio, (uint16_t)samples[i]);
    m_audio_samples += count;
}

void VideoRecorder::stop(uint64_t clock)
{
    compat_lock_guard lock(m_mutex);
    if (m_state.load() != RECORDING) return;
    queue_due(clock);
    m_stopping = true;
    m_state = FINISHING;
}

void VideoRecorder::abort()
{
    compat_lock_guard lock(m_mutex);
    if (m_state.load() != RECORDING && m_state.load() != FINISHING) return;
    m_aborted = true;
    m_stopping = true;
    m_queue.clear();
    m_queued_bytes = 0;
    //The worker sees a broken pipe or the exit code and stops there
    m_process.terminate();
}

std::string VideoRecorder::message()
{
    compat_lock_guard lock(m_mutex);
    return m_message;
}

void VideoRecorder::fail(const std::string &why)
{
    compat_lock_guard lock(m_mutex);
    if (m_message.empty()) m_message = why;
    m_stopping = true;
    m_state = FAILED;
}

std::string VideoRecorder::log_tail()
{
    if (m_settings.log_file.empty()) return std::string();
    FILE * f = host_fopen(m_settings.log_file, "rb");
    if (f == nullptr) return std::string();
    std::string text;
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) text.append(buf, n);
    fclose(f);
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' ')) text.pop_back();
    //The last lines say what went wrong; the first ones are often a warning
    size_t pos = text.size();
    for (int lines = 0; lines < 3 && pos != std::string::npos && pos > 0; lines++)
        pos = text.find_last_of('\n', pos - 1);
    return (pos == std::string::npos) ? text : text.substr(pos + 1);
}

void VideoRecorder::worker()
{
    bool broken = false;
    for (;;) {
        Frame f;
        {
            compat_lock_guard lock(m_mutex);
            if (m_queue.empty()) {
                if (m_stopping) break;
                f.count = 0;
            } else {
                f = m_queue.front();
                m_queue.pop_front();
            }
        }
        if (f.count == 0) {
            compat_sleep_ms(2);
            continue;
        }
        for (uint64_t i = 0; i < f.count && !broken; i++) {
            if (m_process.write_input(f.pixels->data(), f.pixels->size())) m_frames_written++;
            else broken = true;
        }
        {
            compat_lock_guard lock(m_mutex);
            if (m_aborted) break;   //The queue is already emptied
            m_queued_bytes -= f.pixels->size();
            if (broken) {
                m_queue.clear();
                m_queued_bytes = 0;
                m_stopping = true;
            }
        }
        if (broken) break;
    }
    finish();
}

void VideoRecorder::finish()
{
    if (m_audio != nullptr) {
        const uint32_t bytes = (uint32_t)(m_audio_samples * 2);
        fseek(m_audio, 0, SEEK_SET);
        write_wav_header(m_audio, m_audio_rate, bytes);
        fclose(m_audio);
        m_audio = nullptr;
    }
    const bool with_audio = m_audio_samples > 0;

    if (!m_process_started) {
        if (with_audio) host_remove_file(m_audio_file);
        fail(m_message.empty() ? "No picture was recorded" : m_message);
        return;
    }

    //abort(): the files are left as they are, unfinished
    auto aborted = [this]() {
        compat_lock_guard lock(m_mutex);
        return m_aborted;
    };
    const std::string left = "The video was not finished. Left on disk: " + m_video_file
                             + (with_audio ? ", " + m_audio_file : std::string());

    const int code = m_process.wait_exit();
    if (aborted()) {
        fail(left);
        return;
    }
    if (code != 0) {
        if (with_audio) host_remove_file(m_audio_file);
        host_remove_file(m_video_file);
        const std::string tail = log_tail();
        fail(tail.empty() ? "ffmpeg exited with code " + std::to_string(code) : tail);
        return;
    }

    if (!with_audio) {
        if (!host_move_file(m_video_file, m_settings.file)) {
            fail("Unable to write " + m_settings.file);
            return;
        }
    } else {
        std::vector<std::string> a;
        a.push_back(m_settings.ffmpeg);
        a.push_back("-hide_banner");
        a.push_back("-nostdin");
        a.push_back("-loglevel"); a.push_back("error");
        a.push_back("-y");
        a.push_back("-i"); a.push_back(m_video_file);
        a.push_back("-i"); a.push_back(m_audio_file);
        a.push_back("-map"); a.push_back("0:v:0");
        a.push_back("-map"); a.push_back("1:a:0");
        a.push_back("-c:v"); a.push_back("copy");
        //The samples come at the rate the machine really makes them, which is
        //a little off the nominal one (the divider is rounded) and written
        //so into the WAV; resampled here, they keep in step with the picture
        a.push_back("-ar"); a.push_back("48000");
        if (m_settings.codec == VIDEO_CODEC_H264 || m_settings.codec == VIDEO_CODEC_H265) {
            a.push_back("-c:a"); a.push_back("aac");
            a.push_back("-b:a"); a.push_back("192k");
            a.push_back("-movflags"); a.push_back("+faststart");
        } else {
            a.push_back("-c:a"); a.push_back("pcm_s16le");
        }
        a.push_back(m_settings.file);

        std::string error;
        int mux_code = -1;
        if (m_process.start(a, m_settings.log_file, false, error)) {
            // An abort between the two runs may have found no child to kill.
            if (aborted()) m_process.terminate();
            mux_code = m_process.wait_exit();
        }
        if (aborted()) {
            fail(left);
            return;
        }
        host_remove_file(m_audio_file);
        if (mux_code != 0) {
            //The picture is there: better a video without sound than nothing
            const std::string tail = error.empty() ? log_tail() : error;
            host_move_file(m_video_file, m_settings.file);
            fail("The sound was not added: " + tail);
            return;
        }
        host_remove_file(m_video_file);
    }

    compat_lock_guard lock(m_mutex);
    m_message = m_settings.file;
    m_state = DONE;
}
