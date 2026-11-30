//----------------------------------------------------------------------------------------------------------------------
/// @file Advice.h
/// @brief Declares the validation tracker's advice: barrier records that order no hazard and dispatches barriers split.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include "Core/Tracker/Hazards.h"
#include "Core/Tracker/TrackerLog.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace rojoRHI::core {
    // Advice is never a valid-usage rule: it carries no identifier, never aborts and does not exist in Release.
    enum class AdviceRule : uint8_t
    {
        Barrier, // A barrier record that orders no observed hazard.
        Batch    // A run of independent dispatches split by barrier calls.
    };

    // Per device, under the tracker's lock: which list labels each rule has advised.
    class AdviceGate
    {
      public:
        // Past it, a rule gives new labels no advice, so labels that carry a frame number grow neither memory nor messages.
        static constexpr size_t kLabels = 256;

        enum class Admit : uint8_t
        {
            Report, // The first finding of the rule under the label: report it with its count.
            Quiet,  // Reported before, or past the bound.
            Bound   // The first label past the bound: say once that the rule stops.
        };

        // Called only for a submission in which the rule found something under `label`.
        Admit admit(AdviceRule rule, std::string_view label);

        // The rule would admit nothing under `label`, so replay need not look for it.
        bool quiet(AdviceRule rule, std::string_view label) const;

      private:
        std::array<std::unordered_set<std::string>, 2> m_labels;
        std::array<bool, 2> m_bounded = {};
    };

    // A run of rule 2 in one list.
    struct DispatchRuns
    {
        uint32_t runs = 0;
        uint32_t firstDispatch = 0; // Counted from 1 over the list's dispatches.
        uint32_t firstLength = 0;
    };

    // A dispatch of a candidate run: its number, counted from 1 over the list's dispatches, and its uses' indices in the log.
    struct DispatchMember
    {
        uint32_t number = 0;
        size_t first = 0;
        size_t last = 0;
    };

    // Rule 2's candidates, read from the list alone: maximal runs of at least three dispatches, each declaring an access and
    // followed by one barrier call that transitions no layout, with no other logging command between, no two of which conflict
    // over the bytes or subresources they observably use. A dispatch that conflicts with a member ends the run when it has three
    // members; with fewer, the members after the last it conflicts with stay. With two, the one barrier may still be owed to a
    // later reader, so batching saves nothing; from three on, two or more barrier calls become one. A list whose candidates hold
    // more than `SubmissionAdvice::kShadowCap` uses has none, so the comparisons stay bounded.
    std::vector<std::vector<DispatchMember>> findDispatchCandidates(const TrackerLog& log);

    // Rule 2's verdict, given in replay. A member after a run's first stays in it only when `independent(member, since)` holds:
    // its uses pass the tracker's checks with every reach from `since`, the run's first barrier call, on, taken away, so no
    // barrier call of the run orders it and batching them after it loses nothing. A member that fails starts the next run.
    class DispatchRunJudge
    {
      public:
        explicit DispatchRunJudge(std::vector<std::vector<DispatchMember>> candidates) : m_candidates(std::move(candidates))
        {
        }

        // Before the event at `index` replays, at `position`; the end of the log is the index past its last event.
        template<typename Independent> void at(size_t index, uint64_t position, const Independent& independent)
        {
            while (m_run < m_candidates.size())
            {
                const std::vector<DispatchMember>& members = m_candidates[m_run];
                if (!m_since.has_value() && members[m_start].last <= index)
                {
                    m_since = position;
                }
                if (m_next == members.size())
                {
                    close(m_start, m_next);
                    ++m_run;
                    m_start = 0;
                    m_next = 1;
                    m_since.reset();
                    continue;
                }
                if (members[m_next].first > index)
                {
                    return;
                }
                if (m_since.has_value() && independent(members[m_next], *m_since))
                {
                    ++m_next;
                    continue;
                }
                close(m_start, m_next);
                m_start = m_next;
                m_next = m_start + 1;
                m_since.reset();
            }
        }

        DispatchRuns runs() const
        {
            return m_found;
        }

      private:
        void close(size_t begin, size_t end);

        std::vector<std::vector<DispatchMember>> m_candidates;
        size_t m_run = 0;
        size_t m_start = 0;
        size_t m_next = 1;
        std::optional<uint64_t> m_since;
        DispatchRuns m_found;
    };

    // Where a barrier record sits in its list: its call counted from 1, its kind and its index among that kind's records.
    struct BarrierSite
    {
        uint32_t call = 0;
        bool texture = false;
        uint32_t index = 0;
        std::string memory;

        bool before(const BarrierSite& other) const;
    };

    // Rule 1's deferred verdict on one barrier record B: the hazard state B's units would have without B, kept beside the
    // real state through the rest of the submission.
    struct AdviceShadow
    {
        uint32_t candidate = 0;
        bool texture = false;
        uint64_t resource = 0;    // A buffer's or a texture's handle bits.
        uint32_t subresource = 0; // A texture's, at `mip * layers + layer`.
        uint64_t begin = 0;       // A buffer's bytes.
        uint64_t end = 0;
        QueueHazards state;
        bool open = true; // Neither settled nor dropped.
    };

    struct AdviceCandidate
    {
        uint32_t slot = 0; // The list's index in the submission.
        BarrierSite site;
        uint32_t open = 0;      // Shadows still undecided.
        bool needed = false;    // A shadow failed a check the real state passed.
        bool displaced = false; // A later barrier record of rule 1's kind settled a shadow: that record is advised instead.
        bool tainted = false;   // Opaque work ran before the verdict.
        bool decided = false;
    };

    struct ListAdvice
    {
        std::string_view label; // The list's own, which outlives its submission's replay.
        uint32_t barrierRecords = 0;
        uint32_t redundant = 0;
        std::optional<BarrierSite> first;
        DispatchRuns runs;
    };

    // One submission's advice, collected under the tracker's lock.
    struct SubmissionAdvice
    {
        // Shadows a submission may hold; a record past it is not judged.
        static constexpr size_t kShadowCap = 4096;

        std::vector<ListAdvice> lists;
        std::vector<AdviceCandidate> candidates;
        std::vector<AdviceShadow> shadows;
        std::unordered_map<uint64_t, std::vector<uint32_t>> buffers; // Shadow indices by buffer, then by texture.
        std::unordered_map<uint64_t, std::vector<uint32_t>> textures;
        struct SeenBytes
        {
            uint64_t bits = 0;
            uint64_t begin = 0;
            uint64_t end = 0; // A whole range runs to the end of every buffer.
            uint64_t position = 0;
        };

        struct SeenSubresources
        {
            uint64_t bits = 0;
            SubresourceRange range;
            uint64_t position = 0;
        };

        // The memory each use and each buffer or texture barrier of the submission named so far, at its position: what a record
        // is judged on. Flat, so noting an event costs one append, and an event repeating the last one's memory adds nothing;
        // only a candidate record reads them. Each holds at most `kShadowCap` entries; past it, nothing more is judged.
        std::vector<SeenBytes> seenBytes;
        std::vector<SeenSubresources> seenSubresources;
        bool seenFull = false;
        size_t created = 0;
        uint32_t undecided = 0;

        // Keeps the containers' capacity, so a submission with no advice allocates nothing.
        void clear(size_t listCount);

        void see(Buffer buffer, uint64_t offset, uint64_t size, uint64_t position);

        void see(Texture texture, const SubresourceRange& range, uint64_t position);

        // Every byte of [begin, end) was named by an event of the submission before `position`, so not by a record of the same
        // barrier call, which takes effect with it.
        bool saw(Buffer buffer, uint64_t begin, uint64_t end, uint64_t position) const;

        bool saw(Texture texture, uint32_t mip, uint32_t layer, uint64_t position) const;
    };

    // A finished submission's message for the list at `slot`.
    struct AdviceMessage
    {
        size_t slot = 0;
        std::string text;
    };

    // The messages a submission's lists earned, after `gate` admits each.
    std::vector<AdviceMessage> adviceMessages(const SubmissionAdvice& advice, AdviceGate& gate, QueueType queue);
} // namespace rojoRHI::core
