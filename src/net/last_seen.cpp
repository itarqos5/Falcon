#include "falcon/net/last_seen.hpp"

#include <algorithm>
#include <deque>

namespace falcon::net {

std::int32_t signatureChecksum(const MessageSignature& signature) {
    std::uint32_t hash = 1;
    for (const std::uint8_t b : signature) hash = hash * 31u + static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int8_t>(b)));
    return static_cast<std::int32_t>(hash);
}

bool LastSeenTracker::addPending(const MessageSignature& signature) {
    if (last_ && *last_ == signature) return false;
    last_ = signature;
    const int slot = tail_;
    tail_ = (tail_ + 1) % kSize;
    ++offset_;
    ring_[static_cast<std::size_t>(slot)] = Entry{signature, true};
    return true;
}

int LastSeenTracker::takeOffset() {
    const int offset = offset_;
    offset_ = 0;
    return offset;
}

// LastSeenMessagesTracker.ignorePending: the first entry still pending with that signature is dropped (from the first place on).
void LastSeenTracker::ignorePending(const MessageSignature& signature) {
    for (std::optional<Entry>& entry : ring_) {
        if (entry && entry->pending && entry->signature == signature) {
            entry.reset();
            return;
        }
    }
}

int MessageSignatureCache::pack(const MessageSignature& signature) const {
    for (std::size_t i = 0; i < entries_.size(); ++i) {
        if (entries_[i] && *entries_[i] == signature) return static_cast<int>(i);
    }
    return -1;
}

std::optional<MessageSignature> MessageSignatureCache::unpack(int index) const {
    if (index < 0 || static_cast<std::size_t>(index) >= entries_.size()) return std::nullopt;
    return entries_[static_cast<std::size_t>(index)];
}

// MessageSignatureCache.push: the new signatures (those seen, then the message's own) are put in front, and each place they
// take pushes the signature that was there to the back of the queue unless the new ones already hold it.
void MessageSignatureCache::push(const std::vector<MessageSignature>& seen, const std::optional<MessageSignature>& signature) {
    std::deque<MessageSignature> queue(seen.begin(), seen.end());
    if (signature) queue.push_back(*signature);
    const std::vector<MessageSignature> incoming(queue.begin(), queue.end());
    for (std::size_t i = 0; !queue.empty() && i < entries_.size(); ++i) {
        const std::optional<MessageSignature> old = entries_[i];
        entries_[i] = queue.back();
        queue.pop_back();
        if (old && std::find(incoming.begin(), incoming.end(), *old) == incoming.end()) queue.push_front(*old);
    }
}

LastSeenTracker::Update LastSeenTracker::generateAndApplyUpdate() {
    Update update;
    update.offset = takeOffset();
    std::int32_t checksum = 1;
    for (int j = 0; j < kSize; ++j) {
        std::optional<Entry>& entry = ring_[static_cast<std::size_t>((tail_ + j) % kSize)];
        if (!entry) continue;
        update.acknowledged |= 1u << j;
        update.seen.push_back(entry->signature);
        checksum = static_cast<std::int32_t>(static_cast<std::uint32_t>(checksum) * 31u + static_cast<std::uint32_t>(signatureChecksum(entry->signature)));
        entry->pending = false;  // (it stays in the window, acknowledged)
    }
    const std::int8_t low = static_cast<std::int8_t>(checksum);
    update.checksum = static_cast<std::uint8_t>(low == 0 ? 1 : low);
    return update;
}

}  // namespace falcon::net
