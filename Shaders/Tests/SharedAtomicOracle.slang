//----------------------------------------------------------------------------------------------------------------------
/// @file SharedAtomicOracle.slang
/// @brief Conformance oracle for 32-bit integer atomics on group-shared memory in the `Atomic<T>` spelling: groups of
/// 128 threads contend on group-shared scalars and arrays, and after a group barrier each group writes its own slice.
//----------------------------------------------------------------------------------------------------------------------

import RojoRHI;
import SharedAtomicTest;

// Each group owns a contiguous slice of `kGroupOutputWords` words: counters, bit words, scalars and four per-thread
// arrays (`kReturned`, `kScalarReturned`, `kOrReturned` and `kSignedScalarReturned`). An entry writes only what it
// uses; every untouched word stays at the host's guard pattern.
static const uint kThreads = 128;
static const uint kCounters = 8;
static const uint kWords = 4;
static const uint kScalar = kCounters + kWords;
static const uint kSignedScalar = kScalar + 1;
static const uint kReturned = 16;
static const uint kScalarReturned = kReturned + kThreads;
static const uint kOrReturned = kScalarReturned + kThreads;
static const uint kSignedScalarReturned = kOrReturned + kThreads;
static const uint kGroupOutputWords = kSignedScalarReturned + kThreads;
static const uint kOrInitial = 0x01010100u;

groupshared Atomic<uint> gCounters[kCounters];
groupshared Atomic<uint> gWords[kWords];
groupshared Atomic<uint> gScalar;
groupshared Atomic<int> gSignedCounters[kCounters];
groupshared Atomic<int> gSignedWords[kWords];
groupshared Atomic<int> gSignedScalar;

uint groupBase(uint group)
{
    return group * kGroupOutputWords;
}

// Thread i owns bit i / 4 of word i % 4 when this holds, so each bit has at most one writer, a lost operation shows,
// bit 31 is exercised, and every word and group ends with a pattern of its own.
bool ownsBit(uint i, uint group)
{
    uint bit = i / kWords;
    uint word = i % kWords;
    return (bit >= word + group * 4) && (((bit + word + group) % 5) != 0);
}

// Every owner sets its own bit (some already set in `kOrInitial`), and two threads per word also set bit 0 (clear in
// `kOrInitial` and never owned), so xor and add produce a different final word while lost unique bits still show.
uint orMask(uint i, uint group)
{
    uint bit = i / kWords;
    uint mask = ownsBit(i, group) ? (1u << bit) : 0u;
    if (bit == 28 || bit == 29)
        mask |= 1u;
    return mask;
}

// Counter b in 0..7 takes 2b + 9 threads (9..23, summing to 128), so every counter has contenders and a count of its own.
uint histogramCounter(uint i)
{
    uint bin = 0;
    uint limit = 9;
    while (i >= limit)
    {
        ++bin;
        limit += 2 * bin + 9;
    }
    return bin;
}

// The values of the min and max entries: the top byte differs among the contenders of each counter and crosses the sign
// bit in both groups, so unsigned and signed comparison pick different threads.
uint comparedValue(uint i, uint group)
{
    return ((((i + group * 37) * 167) & 0xFF) << 24) | (group << 8) | i;
}

void storeCounters(rojoRHI::Addr output, uint base, uint i)
{
    if (i < kCounters)
        rojoRHI::store<uint>(output, base + i, gCounters[i].load());
}

void storeSignedCounters(rojoRHI::Addr output, uint base, uint i)
{
    if (i < kCounters)
        rojoRHI::store<uint>(output, base + i, uint(gSignedCounters[i].load()));
}

void storeWords(rojoRHI::Addr output, uint base, uint i)
{
    if (i < kWords)
        rojoRHI::store<uint>(output, base + kCounters + i, gWords[i].load());
}

void storeSignedWords(rojoRHI::Addr output, uint base, uint i)
{
    if (i < kWords)
        rojoRHI::store<uint>(output, base + kCounters + i, uint(gSignedWords[i].load()));
}

[shader("compute")]
[numthreads(128, 1, 1)]
void histogramMain(uint i : SV_GroupIndex, uint3 groupId : SV_GroupID)
{
    SharedAtomicRoot root = rojoRHI::root<SharedAtomicRoot>();
    uint group = groupId.x;
    uint base = groupBase(group);
    if (i < kCounters)
        gCounters[i].store(0);
    if (i < kWords)
        gWords[i].store(kOrInitial);
    uint signedScalarInitial = (group == 0) ? 0x7FFFFFC0u : 0x80000040u;
    if (i == 0)
    {
        gScalar.store(0);
        gSignedScalar.store(int(signedScalarInitial));
    }
    GroupMemoryBarrierWithGroupSync();
    uint step = 1 + group;
    uint returned = gCounters[histogramCounter(i)].add(step);
    uint mask = orMask(i, group);
    uint orReturned = 0;
    if (mask != 0)
        orReturned = gWords[i % kWords].or(mask);
    uint scalarReturned = gScalar.add(step);
    int signedStep = (group == 0) ? 1 : -2;
    int signedScalarReturned = gSignedScalar.add(signedStep);
    GroupMemoryBarrierWithGroupSync();
    storeCounters(root.output, base, i);
    storeWords(root.output, base, i);
    if (i == 0)
    {
        rojoRHI::store<uint>(root.output, base + kScalar, gScalar.load());
        rojoRHI::store<uint>(root.output, base + kSignedScalar, uint(gSignedScalar.load()));
    }
    rojoRHI::store<uint>(root.output, base + kReturned + i, returned);
    rojoRHI::store<uint>(root.output, base + kScalarReturned + i, scalarReturned);
    if (mask != 0)
        rojoRHI::store<uint>(root.output, base + kOrReturned + i, orReturned);
    rojoRHI::store<uint>(root.output, base + kSignedScalarReturned + i, uint(signedScalarReturned));
}

[shader("compute")]
[numthreads(128, 1, 1)]
void signedHistogramMain(uint i : SV_GroupIndex, uint3 groupId : SV_GroupID)
{
    SharedAtomicRoot root = rojoRHI::root<SharedAtomicRoot>();
    uint group = groupId.x;
    uint base = groupBase(group);
    uint counterInitial = (group == 0) ? 0x80000004u : 0x7FFFFFF8u;
    if (i < kCounters)
        gSignedCounters[i].store(int(counterInitial));
    if (i < kWords)
        gSignedWords[i].store(int(kOrInitial));
    if (i == 0)
    {
        gScalar.store(kOrInitial);
        gSignedScalar.store(int(kOrInitial));
    }
    GroupMemoryBarrierWithGroupSync();
    int step = (group == 0) ? -1 : 2;
    int returned = gSignedCounters[histogramCounter(i)].add(step);
    uint mask = orMask(i, group);
    int orReturned = 0;
    uint scalarOrReturned = 0;
    int signedScalarOrReturned = 0;
    if (mask != 0)
    {
        orReturned = gSignedWords[i % kWords].or(int(mask));
        if ((i % kWords) == 0)
        {
            scalarOrReturned = gScalar.or(mask);
            signedScalarOrReturned = gSignedScalar.or(int(mask));
        }
    }
    GroupMemoryBarrierWithGroupSync();
    storeSignedCounters(root.output, base, i);
    storeSignedWords(root.output, base, i);
    if (i == 0)
    {
        rojoRHI::store<uint>(root.output, base + kScalar, gScalar.load());
        rojoRHI::store<uint>(root.output, base + kSignedScalar, uint(gSignedScalar.load()));
    }
    rojoRHI::store<uint>(root.output, base + kReturned + i, uint(returned));
    if (mask != 0)
    {
        rojoRHI::store<uint>(root.output, base + kOrReturned + i, uint(orReturned));
        if ((i % kWords) == 0)
        {
            rojoRHI::store<uint>(root.output, base + kScalarReturned + i, scalarOrReturned);
            rojoRHI::store<uint>(root.output, base + kSignedScalarReturned + i, uint(signedScalarOrReturned));
        }
    }
}

[shader("compute")]
[numthreads(128, 1, 1)]
void andMain(uint i : SV_GroupIndex, uint3 groupId : SV_GroupID)
{
    SharedAtomicRoot root = rojoRHI::root<SharedAtomicRoot>();
    uint group = groupId.x;
    uint base = groupBase(group);
    if (i < kWords)
        gWords[i].store(0xFFFFFFFFu);
    if (i == 0)
        gScalar.store(0xFFFFFFFFu);
    GroupMemoryBarrierWithGroupSync();
    bool owns = ownsBit(i, group);
    uint returned = 0;
    uint scalarReturned = 0;
    if (owns)
    {
        uint mask = ~(1u << (i / kWords));
        returned = gWords[i % kWords].and(mask);
        if ((i % kWords) == 0)
            scalarReturned = gScalar.and(mask);
    }
    GroupMemoryBarrierWithGroupSync();
    storeWords(root.output, base, i);
    if (i == 0)
        rojoRHI::store<uint>(root.output, base + kScalar, gScalar.load());
    if (owns)
    {
        rojoRHI::store<uint>(root.output, base + kReturned + i, returned);
        if ((i % kWords) == 0)
            rojoRHI::store<uint>(root.output, base + kScalarReturned + i, scalarReturned);
    }
}

[shader("compute")]
[numthreads(128, 1, 1)]
void signedAndMain(uint i : SV_GroupIndex, uint3 groupId : SV_GroupID)
{
    SharedAtomicRoot root = rojoRHI::root<SharedAtomicRoot>();
    uint group = groupId.x;
    uint base = groupBase(group);
    if (i < kWords)
        gSignedWords[i].store(-1);
    if (i == 0)
        gSignedScalar.store(-1);
    GroupMemoryBarrierWithGroupSync();
    bool owns = ownsBit(i, group);
    int returned = 0;
    int scalarReturned = 0;
    if (owns)
    {
        int mask = int(~(1u << (i / kWords)));
        returned = gSignedWords[i % kWords].and(mask);
        if ((i % kWords) == 0)
            scalarReturned = gSignedScalar.and(mask);
    }
    GroupMemoryBarrierWithGroupSync();
    storeSignedWords(root.output, base, i);
    if (i == 0)
        rojoRHI::store<uint>(root.output, base + kSignedScalar, uint(gSignedScalar.load()));
    if (owns)
    {
        rojoRHI::store<uint>(root.output, base + kReturned + i, uint(returned));
        if ((i % kWords) == 0)
            rojoRHI::store<uint>(root.output, base + kScalarReturned + i, uint(scalarReturned));
    }
}

// The words start with half their bits set, which tells xor from or and and.
[shader("compute")]
[numthreads(128, 1, 1)]
void xorMain(uint i : SV_GroupIndex, uint3 groupId : SV_GroupID)
{
    SharedAtomicRoot root = rojoRHI::root<SharedAtomicRoot>();
    uint group = groupId.x;
    uint base = groupBase(group);
    if (i < kWords)
        gWords[i].store(0x0F0F0F0Fu);
    if (i == 0)
        gScalar.store(0x0F0F0F0Fu);
    GroupMemoryBarrierWithGroupSync();
    bool owns = ownsBit(i, group);
    uint returned = 0;
    uint scalarReturned = 0;
    if (owns)
    {
        uint mask = 1u << (i / kWords);
        returned = gWords[i % kWords].xor(mask);
        if ((i % kWords) == 0)
            scalarReturned = gScalar.xor(mask);
    }
    GroupMemoryBarrierWithGroupSync();
    storeWords(root.output, base, i);
    if (i == 0)
        rojoRHI::store<uint>(root.output, base + kScalar, gScalar.load());
    if (owns)
    {
        rojoRHI::store<uint>(root.output, base + kReturned + i, returned);
        if ((i % kWords) == 0)
            rojoRHI::store<uint>(root.output, base + kScalarReturned + i, scalarReturned);
    }
}

[shader("compute")]
[numthreads(128, 1, 1)]
void signedXorMain(uint i : SV_GroupIndex, uint3 groupId : SV_GroupID)
{
    SharedAtomicRoot root = rojoRHI::root<SharedAtomicRoot>();
    uint group = groupId.x;
    uint base = groupBase(group);
    if (i < kWords)
        gSignedWords[i].store(0x0F0F0F0F);
    if (i == 0)
        gSignedScalar.store(0x0F0F0F0F);
    GroupMemoryBarrierWithGroupSync();
    bool owns = ownsBit(i, group);
    int returned = 0;
    int scalarReturned = 0;
    if (owns)
    {
        int mask = int(1u << (i / kWords));
        returned = gSignedWords[i % kWords].xor(mask);
        if ((i % kWords) == 0)
            scalarReturned = gSignedScalar.xor(mask);
    }
    GroupMemoryBarrierWithGroupSync();
    storeSignedWords(root.output, base, i);
    if (i == 0)
        rojoRHI::store<uint>(root.output, base + kSignedScalar, uint(gSignedScalar.load()));
    if (owns)
    {
        rojoRHI::store<uint>(root.output, base + kReturned + i, uint(returned));
        if ((i % kWords) == 0)
            rojoRHI::store<uint>(root.output, base + kScalarReturned + i, uint(scalarReturned));
    }
}

[shader("compute")]
[numthreads(128, 1, 1)]
void minMain(uint i : SV_GroupIndex, uint3 groupId : SV_GroupID)
{
    SharedAtomicRoot root = rojoRHI::root<SharedAtomicRoot>();
    uint group = groupId.x;
    uint base = groupBase(group);
    if (i < kCounters)
        gCounters[i].store(0xFFFFFFFFu);
    if (i == 0)
        gScalar.store(0xFFFFFFFFu);
    GroupMemoryBarrierWithGroupSync();
    uint value = comparedValue(i, group);
    uint returned = gCounters[i % kCounters].min(value);
    uint scalarReturned = gScalar.min(value);
    GroupMemoryBarrierWithGroupSync();
    storeCounters(root.output, base, i);
    if (i == 0)
        rojoRHI::store<uint>(root.output, base + kScalar, gScalar.load());
    rojoRHI::store<uint>(root.output, base + kReturned + i, returned);
    rojoRHI::store<uint>(root.output, base + kScalarReturned + i, scalarReturned);
}

[shader("compute")]
[numthreads(128, 1, 1)]
void maxMain(uint i : SV_GroupIndex, uint3 groupId : SV_GroupID)
{
    SharedAtomicRoot root = rojoRHI::root<SharedAtomicRoot>();
    uint group = groupId.x;
    uint base = groupBase(group);
    if (i < kCounters)
        gCounters[i].store(0);
    if (i == 0)
        gScalar.store(0);
    GroupMemoryBarrierWithGroupSync();
    uint value = comparedValue(i, group);
    uint returned = gCounters[i % kCounters].max(value);
    uint scalarReturned = gScalar.max(value);
    GroupMemoryBarrierWithGroupSync();
    storeCounters(root.output, base, i);
    if (i == 0)
        rojoRHI::store<uint>(root.output, base + kScalar, gScalar.load());
    rojoRHI::store<uint>(root.output, base + kReturned + i, returned);
    rojoRHI::store<uint>(root.output, base + kScalarReturned + i, scalarReturned);
}

[shader("compute")]
[numthreads(128, 1, 1)]
void signedMinMain(uint i : SV_GroupIndex, uint3 groupId : SV_GroupID)
{
    SharedAtomicRoot root = rojoRHI::root<SharedAtomicRoot>();
    uint group = groupId.x;
    uint base = groupBase(group);
    if (i < kCounters)
        gSignedCounters[i].store(0x7FFFFFFF);
    if (i == 0)
        gSignedScalar.store(0x7FFFFFFF);
    GroupMemoryBarrierWithGroupSync();
    int value = int(comparedValue(i, group));
    int returned = gSignedCounters[i % kCounters].min(value);
    int scalarReturned = gSignedScalar.min(value);
    GroupMemoryBarrierWithGroupSync();
    storeSignedCounters(root.output, base, i);
    if (i == 0)
        rojoRHI::store<uint>(root.output, base + kSignedScalar, uint(gSignedScalar.load()));
    rojoRHI::store<uint>(root.output, base + kReturned + i, uint(returned));
    rojoRHI::store<uint>(root.output, base + kScalarReturned + i, uint(scalarReturned));
}

[shader("compute")]
[numthreads(128, 1, 1)]
void signedMaxMain(uint i : SV_GroupIndex, uint3 groupId : SV_GroupID)
{
    SharedAtomicRoot root = rojoRHI::root<SharedAtomicRoot>();
    uint group = groupId.x;
    uint base = groupBase(group);
    if (i < kCounters)
        gSignedCounters[i].store(int(0x80000000u));
    if (i == 0)
        gSignedScalar.store(int(0x80000000u));
    GroupMemoryBarrierWithGroupSync();
    int value = int(comparedValue(i, group));
    int returned = gSignedCounters[i % kCounters].max(value);
    int scalarReturned = gSignedScalar.max(value);
    GroupMemoryBarrierWithGroupSync();
    storeSignedCounters(root.output, base, i);
    if (i == 0)
        rojoRHI::store<uint>(root.output, base + kSignedScalar, uint(gSignedScalar.load()));
    rojoRHI::store<uint>(root.output, base + kReturned + i, uint(returned));
    rojoRHI::store<uint>(root.output, base + kScalarReturned + i, uint(scalarReturned));
}

// Every thread exchanges a distinct value of its own into a shared counter and the scalar, so each returned value is
// the predecessor of the value written and the chain runs from the initial value through every contender to the final.
[shader("compute")]
[numthreads(128, 1, 1)]
void exchangeMain(uint i : SV_GroupIndex, uint3 groupId : SV_GroupID)
{
    SharedAtomicRoot root = rojoRHI::root<SharedAtomicRoot>();
    uint group = groupId.x;
    uint base = groupBase(group);
    if (i < kCounters)
        gCounters[i].store(1000 + group * 100 + i);
    if (i == 0)
        gScalar.store(2000 + group);
    GroupMemoryBarrierWithGroupSync();
    uint written = group * kThreads + i + 1;
    uint returned = gCounters[i % kCounters].exchange(written);
    uint scalarReturned = gScalar.exchange(written);
    GroupMemoryBarrierWithGroupSync();
    storeCounters(root.output, base, i);
    if (i == 0)
        rojoRHI::store<uint>(root.output, base + kScalar, gScalar.load());
    rojoRHI::store<uint>(root.output, base + kReturned + i, returned);
    rojoRHI::store<uint>(root.output, base + kScalarReturned + i, scalarReturned);
}

[shader("compute")]
[numthreads(128, 1, 1)]
void signedExchangeMain(uint i : SV_GroupIndex, uint3 groupId : SV_GroupID)
{
    SharedAtomicRoot root = rojoRHI::root<SharedAtomicRoot>();
    uint group = groupId.x;
    uint base = groupBase(group);
    if (i < kCounters)
        gSignedCounters[i].store(-int(1000 + group * 100 + i));
    if (i == 0)
        gSignedScalar.store(-int(2000 + group));
    GroupMemoryBarrierWithGroupSync();
    int written = -int(group * kThreads + i + 1);
    int returned = gSignedCounters[i % kCounters].exchange(written);
    int scalarReturned = gSignedScalar.exchange(written);
    GroupMemoryBarrierWithGroupSync();
    storeSignedCounters(root.output, base, i);
    if (i == 0)
        rojoRHI::store<uint>(root.output, base + kSignedScalar, uint(gSignedScalar.load()));
    rojoRHI::store<uint>(root.output, base + kReturned + i, uint(returned));
    rojoRHI::store<uint>(root.output, base + kScalarReturned + i, uint(scalarReturned));
}

// Known initial and operand values for deterministic old-value and new-value checks of add (0), or (1), and (2),
// xor (3), min updating (4) and keeping (5), and max updating (6) and keeping (7). `tag` separates groups and
// array vs scalar targets (0..1 for array, 2..3 for scalar).
uint returnOpInitial(uint op, uint tag)
{
    switch (op)
    {
    case 0: return 0xFFFFFFE0u + tag * 5u;
    case 1: return 0xA5000F0Fu ^ (tag * 0x00100000u);
    case 2: return 0xF0CA3519u ^ (tag * 0x00100000u);
    case 3: return 0x12345678u + tag * 0x00010000u;
    case 4: return 0x80000100u + tag;
    case 5: return 0x00000200u + tag * 2u;
    case 6: return 0x00000300u + tag * 2u;
    default: return 0x80000400u + tag;
    }
}

uint returnOpArg(uint op, uint tag)
{
    switch (op)
    {
    case 0: return 0x25u + tag * 3u;
    case 1: return 0x0F0F00F5u;
    case 2: return 0x3CF05A3Cu;
    case 3: return 0xA5A5A5A5u;
    case 4: return 0x00000200u + tag * 2u;
    case 5: return 0x80000100u + tag;
    case 6: return 0x80000400u + tag;
    default: return 0x00000300u + tag * 2u;
    }
}

int signedReturnOpInitial(uint op, uint tag)
{
    switch (op)
    {
    case 0: return ((tag & 1u) == 0u) ? int(0x7FFFFFF0u - (tag / 2u) * 5u) : int(0x80000010u + (tag / 2u) * 5u);
    case 1: return int(0x85000F0Fu ^ (tag * 0x00100000u));
    case 2: return int(0xF0CA3519u ^ (tag * 0x00100000u));
    case 3: return int(0x92345678u + tag * 0x00010000u);
    case 4: return int(0x00000200u + tag * 2u);
    case 5: return int(0x80000100u + tag);
    case 6: return int(0x80000400u + tag);
    default: return int(0x00000300u + tag * 2u);
    }
}

int signedReturnOpArg(uint op, uint tag)
{
    switch (op)
    {
    case 0: return ((tag & 1u) == 0u) ? int(0x20u + (tag / 2u) * 7u) : -int(0x20u + (tag / 2u) * 7u);
    case 1: return int(0x8F0F00F5u);
    case 2: return int(0x3CF05A3Cu);
    case 3: return int(0xA5A5A5A5u);
    case 4: return int(0x80000100u + tag);
    case 5: return int(0x00000200u + tag * 2u);
    case 6: return int(0x00000300u + tag * 2u);
    default: return int(0x80000400u + tag);
    }
}

// Deterministic single-writer phases check both the returned old value and the stored new value for add, or, and, xor,
// min and max on both the array and the scalar, with no contention.
[shader("compute")]
[numthreads(128, 1, 1)]
void returnedValuesMain(uint i : SV_GroupIndex, uint3 groupId : SV_GroupID)
{
    SharedAtomicRoot root = rojoRHI::root<SharedAtomicRoot>();
    uint group = groupId.x;
    uint base = groupBase(group);
    if (i < kCounters)
        gCounters[i].store(returnOpInitial(i, group));
    GroupMemoryBarrierWithGroupSync();
    uint arrayOld = 0;
    if (i >= kCounters && i < 2 * kCounters)
    {
        uint op = i - kCounters;
        uint arg = returnOpArg(op, group);
        switch (op)
        {
        case 0: arrayOld = gCounters[0].add(arg); break;
        case 1: arrayOld = gCounters[1].or(arg); break;
        case 2: arrayOld = gCounters[2].and(arg); break;
        case 3: arrayOld = gCounters[3].xor(arg); break;
        case 4: arrayOld = gCounters[4].min(arg); break;
        case 5: arrayOld = gCounters[5].min(arg); break;
        case 6: arrayOld = gCounters[6].max(arg); break;
        default: arrayOld = gCounters[7].max(arg); break;
        }
    }
    GroupMemoryBarrierWithGroupSync();
    storeCounters(root.output, base, i);
    if (i >= kCounters && i < 2 * kCounters)
        rojoRHI::store<uint>(root.output, base + kReturned + (i - kCounters), arrayOld);

    uint scalarTag = group + 2;
    for (uint op = 0; op < kCounters; ++op)
    {
        if (i == op)
            gScalar.store(returnOpInitial(op, scalarTag));
        GroupMemoryBarrierWithGroupSync();
        if (i == kCounters + op)
        {
            uint arg = returnOpArg(op, scalarTag);
            uint oldVal = 0;
            switch (op)
            {
            case 0: oldVal = gScalar.add(arg); break;
            case 1: oldVal = gScalar.or(arg); break;
            case 2: oldVal = gScalar.and(arg); break;
            case 3: oldVal = gScalar.xor(arg); break;
            case 4:
            case 5: oldVal = gScalar.min(arg); break;
            default: oldVal = gScalar.max(arg); break;
            }
            rojoRHI::store<uint>(root.output, base + kScalarReturned + op, oldVal);
        }
        GroupMemoryBarrierWithGroupSync();
        if (i == 2 * kCounters + op)
            rojoRHI::store<uint>(root.output, base + kScalarReturned + kCounters + op, gScalar.load());
        GroupMemoryBarrierWithGroupSync();
    }
}

[shader("compute")]
[numthreads(128, 1, 1)]
void signedReturnedValuesMain(uint i : SV_GroupIndex, uint3 groupId : SV_GroupID)
{
    SharedAtomicRoot root = rojoRHI::root<SharedAtomicRoot>();
    uint group = groupId.x;
    uint base = groupBase(group);
    if (i < kCounters)
        gSignedCounters[i].store(signedReturnOpInitial(i, group));
    GroupMemoryBarrierWithGroupSync();
    int arrayOld = 0;
    if (i >= kCounters && i < 2 * kCounters)
    {
        uint op = i - kCounters;
        int arg = signedReturnOpArg(op, group);
        switch (op)
        {
        case 0: arrayOld = gSignedCounters[0].add(arg); break;
        case 1: arrayOld = gSignedCounters[1].or(arg); break;
        case 2: arrayOld = gSignedCounters[2].and(arg); break;
        case 3: arrayOld = gSignedCounters[3].xor(arg); break;
        case 4: arrayOld = gSignedCounters[4].min(arg); break;
        case 5: arrayOld = gSignedCounters[5].min(arg); break;
        case 6: arrayOld = gSignedCounters[6].max(arg); break;
        default: arrayOld = gSignedCounters[7].max(arg); break;
        }
    }
    GroupMemoryBarrierWithGroupSync();
    storeSignedCounters(root.output, base, i);
    if (i >= kCounters && i < 2 * kCounters)
        rojoRHI::store<uint>(root.output, base + kReturned + (i - kCounters), uint(arrayOld));

    uint scalarTag = group + 2;
    for (uint op = 0; op < kCounters; ++op)
    {
        if (i == op)
            gSignedScalar.store(signedReturnOpInitial(op, scalarTag));
        GroupMemoryBarrierWithGroupSync();
        if (i == kCounters + op)
        {
            int arg = signedReturnOpArg(op, scalarTag);
            int oldVal = 0;
            switch (op)
            {
            case 0: oldVal = gSignedScalar.add(arg); break;
            case 1: oldVal = gSignedScalar.or(arg); break;
            case 2: oldVal = gSignedScalar.and(arg); break;
            case 3: oldVal = gSignedScalar.xor(arg); break;
            case 4:
            case 5: oldVal = gSignedScalar.min(arg); break;
            default: oldVal = gSignedScalar.max(arg); break;
            }
            rojoRHI::store<uint>(root.output, base + kScalarReturned + op, uint(oldVal));
        }
        GroupMemoryBarrierWithGroupSync();
        if (i == 2 * kCounters + op)
            rojoRHI::store<uint>(root.output, base + kScalarReturned + kCounters + op, uint(gSignedScalar.load()));
        GroupMemoryBarrierWithGroupSync();
    }
}

// One thread stores the scalar and the first `kCounters` threads store the array; after a group barrier every thread
// loads both.
[shader("compute")]
[numthreads(128, 1, 1)]
void loadStoreMain(uint i : SV_GroupIndex, uint3 groupId : SV_GroupID)
{
    SharedAtomicRoot root = rojoRHI::root<SharedAtomicRoot>();
    uint group = groupId.x;
    uint base = groupBase(group);
    if (i < kCounters)
        gCounters[i].store(0xB0000000u | (group << 16) | (i * 17u + 3u));
    if (i == 0)
        gScalar.store(0xA5000001u + group * 0x00110011u);
    GroupMemoryBarrierWithGroupSync();
    uint arrayValue = gCounters[i % kCounters].load();
    uint scalarValue = gScalar.load();
    rojoRHI::store<uint>(root.output, base + kReturned + i, arrayValue);
    rojoRHI::store<uint>(root.output, base + kScalarReturned + i, scalarValue);
}

[shader("compute")]
[numthreads(128, 1, 1)]
void signedLoadStoreMain(uint i : SV_GroupIndex, uint3 groupId : SV_GroupID)
{
    SharedAtomicRoot root = rojoRHI::root<SharedAtomicRoot>();
    uint group = groupId.x;
    uint base = groupBase(group);
    if (i < kCounters)
        gSignedCounters[i].store(-1000 - int(group) * 100 - int(i) * 17);
    if (i == 0)
        gSignedScalar.store(-100000 - int(group) * 12345);
    GroupMemoryBarrierWithGroupSync();
    int arrayValue = gSignedCounters[i % kCounters].load();
    int scalarValue = gSignedScalar.load();
    rojoRHI::store<uint>(root.output, base + kReturned + i, uint(arrayValue));
    rojoRHI::store<uint>(root.output, base + kScalarReturned + i, uint(scalarValue));
}
