//----------------------------------------------------------------------------------------------------------------------
/// @file DrawIdSequences.h
/// @brief Declares the draw sequences that test the `drawid` line of chapter 05 part 4, for the contract and conformance cases.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace rojoRHI::test {
    // One draw of the draw oracle: through the pipeline whose vertex entry reads the draw identifier or the one whose
    // entry does not, directly or from one indirect record holding `drawId`.
    struct DrawIdStep
    {
        bool reading = false;
        bool indirect = false;
        uint32_t drawId = 0; // The record's, for an indirect draw; a direct draw's is 0.
    };

    struct DrawIdSequence
    {
        std::string name;
        std::vector<DrawIdStep> steps;
    };

    // The eight two-draw sequences: the first and the second draw each direct or indirect, with the reading pipeline
    // first and with it second; then reading indirect, non-reading, reading direct, which reads 0 after an indirect
    // draw changed the slot and a draw that reads nothing came between. Every indirect record holds a distinct nonzero
    // identifier, so a value one draw left behind lands another's triangle in the wrong pixel.
    inline std::vector<DrawIdSequence> drawIdSequences()
    {
        std::vector<DrawIdSequence> sequences;
        uint32_t next = 5;
        for (const bool readingFirst : { true, false })
        {
            for (const bool firstIndirect : { false, true })
            {
                for (const bool secondIndirect : { false, true })
                {
                    const DrawIdStep first{ readingFirst, firstIndirect, firstIndirect ? next++ : 0 };
                    const DrawIdStep second{ !readingFirst, secondIndirect, secondIndirect ? next++ : 0 };
                    const auto word = [](const DrawIdStep& step) {
                        return std::string(step.reading ? "reading " : "non-reading ") + (step.indirect ? "indirect" : "direct");
                    };
                    sequences.push_back({ word(first) + ", " + word(second), { first, second } });
                }
            }
        }
        sequences.push_back({ "reading indirect, non-reading direct, reading direct", { { true, true, next++ }, { false, false, 0 }, { true, false, 0 } } });
        return sequences;
    }

    // In a list that has drawn nothing: non-reading direct, then reading direct, which reads 0 though no draw before it
    // read the identifier.
    inline DrawIdSequence freshListSequence()
    {
        return { "a fresh list: non-reading direct, reading direct", { { false, false, 0 }, { true, false, 0 } } };
    }
} // namespace rojoRHI::test
