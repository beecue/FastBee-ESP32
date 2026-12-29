#pragma once

#include <cerrno>
#include <cstdint>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/time.h>
#include <unistd.h>
#include <esp_video_ioctl.h>

namespace FastBee::Camera::P4 {

// esp_video 2.6.0, single serialized owner. Board code owns power, SCCB,
// esp_video_init and exclusive device selection. Never accept a path from HTTP.
class VideoCapture {
public:
    enum class Layout { Unverified, Packed420, RGB565LE };
    enum class Result { Consumed, Skipped, Timeout, InvalidFrame, DriverError };
    static constexpr uint32_t Buffers = 3;

    VideoCapture() = default;
    VideoCapture(const VideoCapture&) = delete;
    VideoCapture& operator=(const VideoCapture&) = delete;
    ~VideoCapture() { stop(); }

    // The bound driver must separately verify the packed UYY/VYY layout.
    // V4L2_PIX_FMT_YUV420 alone does not guarantee this memory layout.
    bool start(const char* device, uint16_t width, uint16_t height, bool packedVerified) {
        return start(device, width, height, packedVerified ? Layout::Packed420 : Layout::Unverified);
    }

    bool start(const char* device, uint16_t width, uint16_t height, Layout layout) {
        if ((layout != Layout::Packed420 && layout != Layout::RGB565LE) ||
            !device || !*device || fd_ >= 0 || closeFailed_ ||
            !width || !height || width > 640 || height > 480 || ((width | height) & 15))
            return false;
        fd_ = open(device, O_RDWR);
        if (fd_ < 0) return false;
        const bool rgb = layout == Layout::RGB565LE;
        expected_ = static_cast<uint32_t>(width) * height * (rgb ? 4 : 3) / 2;
        if (!prepare(width, height, rgb ? V4L2_PIX_FMT_RGB565 : V4L2_PIX_FMT_YUV420)) {
            stop();
            return false;
        }
        streaming_ = true;
        return true;
    }

    // The consumer may synchronously encode or sample, never send on a socket
    // or retain the borrowed pointer. Return the buffer even on a dropped frame.
    template<class Consumer>
    Result consume(Consumer&& consumer) {
        static_assert(noexcept(consumer(static_cast<uint8_t*>(nullptr), uint32_t{})),
                      "Frame consumers must not throw while holding a buffer");
        if (!streaming_ || borrowed_ || failed_) return Result::DriverError;
        auto buf = captureBuffer();
        if (ioctl(fd_, VIDIOC_DQBUF, &buf) != 0) {
            if (errno == ETIMEDOUT) return Result::Timeout;
            failed_ = true;
            return Result::DriverError;
        }
        if (buf.index >= Buffers) {
            failed_ = true;
            return Result::DriverError;
        }
        borrowed_ = true;
        // esp_video 2.6.0 returns the driver-owned MMAP payload in m.userptr
        // on DQBUF. The stream releases all MMAP buffers on last close.
        Result result = Result::InvalidFrame;
        if ((buf.flags & V4L2_BUF_FLAG_MAPPED) && !(buf.flags & V4L2_BUF_FLAG_ERROR) &&
            buf.m.userptr && buf.bytesused == expected_) {
            auto* pixels = reinterpret_cast<uint8_t*>(buf.m.userptr);
            result = consumer(pixels, expected_) ? Result::Consumed : Result::Skipped;
        }
        borrowed_ = false;
        if (ioctl(fd_, VIDIOC_QBUF, &buf) != 0) {
            failed_ = true;
            return Result::DriverError;
        }
        return result;
    }

    bool stop() {
        if (borrowed_ || closeFailed_) return false;
        if (fd_ < 0) return true;
        if (streaming_) {
            failed_ = true;
            int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
            if (ioctl(fd_, VIDIOC_STREAMOFF, &type) != 0) return false;
            streaming_ = false;
        }
        closeFailed_ = close(fd_) != 0;
        fd_ = -1; // Never retry close on a potentially reused descriptor.
        failed_ = false;
        return !closeFailed_;
    }

private:
    static v4l2_buffer captureBuffer() {
        v4l2_buffer buf{};
        buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        buf.memory = V4L2_MEMORY_MMAP;
        return buf;
    }

    bool prepare(uint16_t width, uint16_t height, uint32_t format) {
        timeval timeout{0, 200000};
        if (ioctl(fd_, VIDIOC_S_DQBUF_TIMEOUT, &timeout) != 0) return false;
        timeout = {};
        if (ioctl(fd_, VIDIOC_G_DQBUF_TIMEOUT, &timeout) != 0 || timeout.tv_sec != 0 ||
            timeout.tv_usec <= 0 || timeout.tv_usec > 200000) return false;
        v4l2_format fmt{};
        fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        if (ioctl(fd_, VIDIOC_G_FMT, &fmt) != 0 ||
            fmt.fmt.pix.width != width || fmt.fmt.pix.height != height) return false;
        fmt.fmt.pix.pixelformat = format;
        if (ioctl(fd_, VIDIOC_S_FMT, &fmt) != 0 || ioctl(fd_, VIDIOC_G_FMT, &fmt) != 0 ||
            fmt.fmt.pix.width != width || fmt.fmt.pix.height != height ||
            fmt.fmt.pix.pixelformat != format) return false;
        v4l2_requestbuffers request{};
        request.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        request.memory = V4L2_MEMORY_MMAP;
        request.count = Buffers;
        if (ioctl(fd_, VIDIOC_REQBUFS, &request) != 0 || request.count != Buffers) return false;
        for (uint32_t i = 0; i < Buffers; ++i) {
            auto buf = captureBuffer();
            buf.index = i;
            if (ioctl(fd_, VIDIOC_QUERYBUF, &buf) != 0 || buf.length != expected_ ||
                ioctl(fd_, VIDIOC_QBUF, &buf) != 0) return false;
        }
        int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        return ioctl(fd_, VIDIOC_STREAMON, &type) == 0;
    }

    int fd_ = -1;
    uint32_t expected_ = 0;
    bool streaming_ = false, borrowed_ = false, failed_ = false, closeFailed_ = false;
};

}  // namespace FastBee::Camera::P4
