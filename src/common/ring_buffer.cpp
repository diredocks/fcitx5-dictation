#include "common/ring_buffer.h"

#include <algorithm>
#include <cstring>

namespace fcitx::dictation {

PcmRingBuffer::PcmRingBuffer(std::size_t capacitySamples)
    : capacity_(capacitySamples > 0 ? capacitySamples : kDefaultCapacitySamples),
      storage_(capacity_) {}

void PcmRingBuffer::copyToStorage(std::span<const int16_t> samples) noexcept {
    if (samples.size() >= capacity_) {
        droppedSamples_ += size_ + (samples.size() - capacity_);
        const std::size_t offset = samples.size() - capacity_;
        std::memcpy(storage_.data(), samples.data() + offset,
                    capacity_ * sizeof(int16_t));
        head_ = 0;
        size_ = capacity_;
        return;
    }

    if (size_ + samples.size() > capacity_) {
        const std::size_t drop = (size_ + samples.size()) - capacity_;
        head_ = (head_ + drop) % capacity_;
        size_ -= drop;
        droppedSamples_ += drop;
    }

    const std::size_t writePos = (head_ + size_) % capacity_;
    const std::size_t first = std::min(samples.size(), capacity_ - writePos);
    std::memcpy(storage_.data() + writePos, samples.data(),
                first * sizeof(int16_t));
    const std::size_t second = samples.size() - first;
    if (second > 0) {
        std::memcpy(storage_.data(), samples.data() + first,
                    second * sizeof(int16_t));
    }
    size_ += samples.size();
}

std::size_t PcmRingBuffer::copyFromStorage(std::span<int16_t> dst,
                                           std::size_t maxSamples) noexcept {
    const std::size_t toRead = std::min({dst.size(), maxSamples, size_});
    if (toRead == 0) {
        return 0;
    }

    const std::size_t first = std::min(toRead, capacity_ - head_);
    std::memcpy(dst.data(), storage_.data() + head_, first * sizeof(int16_t));
    const std::size_t second = toRead - first;
    if (second > 0) {
        std::memcpy(dst.data() + first, storage_.data(),
                    second * sizeof(int16_t));
    }
    head_ = (head_ + toRead) % capacity_;
    size_ -= toRead;
    return toRead;
}

void PcmRingBuffer::write(std::span<const int16_t> samples) {
    if (samples.empty()) {
        return;
    }
    {
        std::scoped_lock lock(mutex_);
        if (eof_ || aborted_) {
            return;
        }
        copyToStorage(samples);
    }
    cv_.notify_all();
}

PcmRingBuffer::ReadStatus PcmRingBuffer::read(
    std::vector<int16_t> &out, std::size_t maxSamples, std::stop_token st,
    std::chrono::milliseconds timeout) {
    out.clear();
    if (maxSamples == 0) {
        return ReadStatus::Ok;
    }

    std::unique_lock lock(mutex_);
    cv_.wait_for(lock, st, timeout, [this] {
        return aborted_ || size_ > 0 || eof_;
    });

    if (aborted_) {
        return ReadStatus::Aborted;
    }
    if (size_ > 0) {
        out.resize(std::min(maxSamples, size_));
        copyFromStorage(out, out.size());
        return ReadStatus::Ok;
    }
    return eof_ ? ReadStatus::Eof : ReadStatus::Timeout;
}

PcmRingBuffer::ReadStatus PcmRingBuffer::readFrame(
    std::span<int16_t> dst, std::size_t &samplesRead, std::stop_token st,
    std::chrono::milliseconds timeout) {
    samplesRead = 0;
    if (dst.empty()) {
        return ReadStatus::Ok;
    }

    std::unique_lock lock(mutex_);
    cv_.wait_for(lock, st, timeout, [this, need = dst.size()] {
        return aborted_ || size_ >= need || eof_;
    });

    if (aborted_) {
        return ReadStatus::Aborted;
    }
    if (size_ >= dst.size() || (eof_ && size_ > 0)) {
        samplesRead = copyFromStorage(dst, dst.size());
        return ReadStatus::Ok;
    }
    return eof_ ? ReadStatus::Eof : ReadStatus::Timeout;
}

std::vector<int16_t> PcmRingBuffer::drainAll() {
    std::scoped_lock lock(mutex_);
    std::vector<int16_t> out(size_);
    copyFromStorage(out, out.size());
    return out;
}

void PcmRingBuffer::markEof() {
    {
        std::scoped_lock lock(mutex_);
        eof_ = true;
    }
    cv_.notify_all();
}

void PcmRingBuffer::abort() {
    {
        std::scoped_lock lock(mutex_);
        aborted_ = true;
        eof_ = true;
    }
    cv_.notify_all();
}

std::size_t PcmRingBuffer::available() const {
    std::scoped_lock lock(mutex_);
    return size_;
}

std::size_t PcmRingBuffer::droppedSamples() const {
    std::scoped_lock lock(mutex_);
    return droppedSamples_;
}

} // namespace fcitx::dictation
