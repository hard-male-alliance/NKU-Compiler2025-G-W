#ifndef __BACKEND_MIR_M_FRAME_INFO_H__
#define __BACKEND_MIR_M_FRAME_INFO_H__

#include <unordered_map>
#include <vector>
#include <cstddef>
#include <cstdint>
#include <algorithm>

namespace BE
{
    class MFrameInfo
    {
      public:
        enum class ObjectKind
        {
            LocalVar,   // alloca
            SpillSlot,  // RA spill
            OutArg      // outgoing call args
        };

        struct FrameObject
        {
            int64_t    size      = 0;   // bytes
            int        alignment = 16;  // bytes
            int64_t    offset    = -1;  // bytes from SP after prologue (>=0), assigned by calculateOffsets()
            ObjectKind kind      = ObjectKind::LocalVar;
        };

      private:
        std::unordered_map<size_t, size_t> localIndex_;  // IR register -> local object
        std::vector<FrameObject>           locals_;
        std::vector<FrameObject>           spillSlots_;      // spill slots (indexed by FI)
        int                                paramSize_ = 0;   // outgoing args area (max)
        int                                baseAlign_ = 16;  // default stack alignment

        static int64_t alignTo(int64_t v, int a) { return (v + (a - 1)) & -int64_t(a); }

        static void place(FrameObject& object, int64_t& cursor)
        {
            object.offset = alignTo(cursor, object.alignment);
            cursor        = object.offset + object.size;
        }

      public:
        MFrameInfo() = default;

        void clear()
        {
            localIndex_.clear();
            locals_.clear();
            spillSlots_.clear();
            paramSize_ = 0;
        }

        void createLocalObject(size_t irRegId, int64_t sizeBytes, int alignment = 16)
        {
            auto [it, fresh] = localIndex_.emplace(irRegId, locals_.size());
            if (fresh) locals_.emplace_back();
            locals_[it->second] = FrameObject{sizeBytes, alignment, -1, ObjectKind::LocalVar};
        }

        int createSpillSlot(int sizeBytes, int alignment = 8)
        {
            int fi = static_cast<int>(spillSlots_.size());
            spillSlots_.push_back(FrameObject{sizeBytes, alignment, -1, ObjectKind::SpillSlot});
            return fi;
        }

        int64_t getObjectOffset(size_t irRegId) const
        {
            auto it = localIndex_.find(irRegId);
            return it == localIndex_.end() ? -1 : locals_[it->second].offset;
        }

        int64_t getSpillSlotOffset(int fi) const
        {
            if (fi < 0 || fi >= static_cast<int>(spillSlots_.size())) return -1;
            return spillSlots_[fi].offset;
        }

        bool hasObject(size_t irRegId) const { return localIndex_.count(irRegId); }

        void setParamAreaSize(int bytes) { paramSize_ = std::max(paramSize_, static_cast<int>(alignTo(bytes, 16))); }
        int  getParamAreaSize() const { return paramSize_; }

        void setBaseAlignment(int a) { baseAlign_ = std::max(8, a); }
        int  getBaseAlignment() const { return baseAlign_; }

        int64_t calculateOffsets()
        {
            int64_t currentOffset = paramSize_;

            // Entry allocas are prepended by the front end. Recover source
            // order within each group and keep scalars in immediate reach
            // even when a large local array is declared first.
            for (bool large : {false, true})
                for (auto it = locals_.rbegin(); it != locals_.rend(); ++it)
                    if ((it->size > 8) == large) place(*it, currentOffset);
            for (auto& slot : spillSlots_) place(slot, currentOffset);

            return alignTo(currentOffset, baseAlign_);
        }

        int64_t getStackSize() const
        {
            int64_t maxOff = paramSize_;
            for (auto& obj : locals_)
                if (obj.offset >= 0) maxOff = std::max(maxOff, obj.offset + obj.size);
            for (auto& slot : spillSlots_)
                if (slot.offset >= 0) maxOff = std::max(maxOff, slot.offset + slot.size);
            return alignTo(maxOff, baseAlign_);
        }

        int64_t createOrGetObject(size_t irRegId, int64_t sizeBytes, int alignment = 16)
        {
            auto offset = getObjectOffset(irRegId);
            if (offset >= 0) return offset;

            createLocalObject(irRegId, sizeBytes, alignment);
            int64_t currentOffset = paramSize_;
            for (auto& obj : locals_)
                if (obj.offset >= 0) currentOffset = std::max(currentOffset, obj.offset + obj.size);

            auto& local = locals_[localIndex_.at(irRegId)];
            place(local, currentOffset);
            return local.offset;
        }
    };
}  // namespace BE

#endif  // __BACKEND_MIR_M_FRAME_INFO_H__
