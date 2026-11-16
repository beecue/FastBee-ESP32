#pragma once

#include <ArduinoJson.h>
#include "utils/SharedJsonSerializer.h"
#include <ESPAsyncWebServer.h>
#include <algorithm>
#include <cstring>
#include <memory>
#include <new>
#include <utility>

namespace FastBee {

// Own the existing document until the response is destroyed. Large JSON no
// longer needs a contiguous serialized String plus AsyncBasicResponse's copy.
// Each TCP fill traverses the document but writes only its requested byte range
// into the small buffer, matching the upstream AsyncJsonResponse strategy.
class JsonDocumentResponse final : public AsyncAbstractResponse {
public:
    explicit JsonDocumentResponse(JsonDocument&& document)
        : document_(std::move(document)) {
        _code = 200;
        _contentType = "application/json";
        _contentLength = measureJson(document_);
        _sendContentLength = true;
    }

    bool _sourceValid() const override { return !document_.overflowed(); }

    size_t _fillBuffer(uint8_t* destination, size_t capacity) override {
        if (capacity == 0 || _sentLength >= _contentLength) return 0;
        if (finalBytes_) {
            if (_sentLength < finalOffset_ || _sentLength >= finalOffset_ + finalSize_) return 0;
            const size_t count = std::min(capacity, finalOffset_ + finalSize_ - _sentLength);
            std::memcpy(destination, finalBytes_.get() + (_sentLength - finalOffset_), count);
            return count;
        }
        RangeWriter writer(destination, _sentLength, capacity);
        serializeJsonShared(document_, writer);
        const size_t written = writer.written();
        if (written > 0 && _sentLength + written == _contentLength) {
            std::unique_ptr<uint8_t[]> staged(new (std::nothrow) uint8_t[written]);
            if (staged) {
                std::memcpy(staged.get(), destination, written);
                finalBytes_ = std::move(staged);
                finalOffset_ = _sentLength;
                finalSize_ = written;
                // Release the larger JSON pool before ACK/FIN. A bounded final
                // range remains available when TCP retries the same offset.
                document_.clear();
            }
        }
        return written;
    }

private:
    class RangeWriter {
    public:
        RangeWriter(uint8_t* destination, size_t skip, size_t capacity)
            : destination_(destination), skip_(skip), capacity_(capacity) {}
        size_t write(uint8_t byte) { return write(&byte, 1); }
        size_t write(const uint8_t* bytes, size_t length) {
            const size_t skipped = std::min(skip_, length);
            skip_ -= skipped;
            const size_t copied = std::min(length - skipped, capacity_ - written_);
            if (copied) {
                std::memcpy(destination_ + written_, bytes + skipped, copied);
                written_ += copied;
            }
            // Serializer must keep traversing after a skipped/full range.
            return length;
        }
        size_t written() const { return written_; }
    private:
        uint8_t* destination_;
        size_t skip_;
        size_t capacity_;
        size_t written_ = 0;
    };
    JsonDocument document_;
    std::unique_ptr<uint8_t[]> finalBytes_;
    size_t finalOffset_ = 0;
    size_t finalSize_ = 0;
};

} // namespace FastBee
