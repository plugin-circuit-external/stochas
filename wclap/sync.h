/*
    What the editor (ui.wasm) and the engine (module.wasm) exchange. Both sides hold a complete SeqAudioProcessor. The editor's never
    plays: it is what the editor edits and shows. Whole states aren't used here, the page ignores the ones it gets. They don't have
    everything a SequenceData has, and sending one for every step that is clicked would be a lot.

        data      module -> UI   DataHeader, the blocks of the data that differ from an empty one, then the blocks of what Undo would bring
                                 back that differ from the data. When a page opens and when the host has loaded a state
        edit      UI -> module   u32 generation, the blocks that the user has changed. Refused if the host has loaded a state since that
                                 generation: the page gets the new data anyway
        command   UI -> module   Command, what the original's editor sends to the audio thread
        hold      UI -> module   nothing: the user still holds a note's play button
        ping      UI -> module   nothing: the page wants a status. While the host stops the audio, only its messages wake the module
        settings  both           SeqEditorSettings. Back once, when a page opens
        status    module -> UI   Status, about 30 times a second
        played    module -> UI   u32 layer, one bit for every cell: which ones have played in the last cycle
        midi      module -> UI   MidiEvent, the last one that came in
        recorded  module -> UI   RecordedNote
*/

#pragma once

#include "EditorState.h"
#include "PluginProcessor.h"

#include <wclap_juce/protocol.h>

#include <bitset>
#include <cstdlib>
#include <cstring>
#include <new>
#include <span>
#include <vector>

/** The settings and the view of an EditorState, whose members are private: it has this struct as a friend. */
struct SeqEditorSettings
{
    int32_t keyboardDisabled, shiftReversed, patLayerLinked, showMidiNumbers, monoProbDisplayMode, mouseSense, defaultVelocity,
        lowestOctave, defaultMono, defaultPoly, ppqOffset, scaleFactor, rightClickAction, colorTheme; // the original saves these
    int32_t editMode, currentLayer, visibleStep, selected, lowCol, highCol, lowRow, highRow;

    static SeqEditorSettings of (const EditorState& e)
    {
        return { e.mKeyboardDisabled, e.mShiftReversed, e.mPatLayerLinked, e.mShowMidiNumbers, (int32_t) e.mMonoProbDisplayMode, e.mMouseSense,
            e.mDefaultVelocity, e.mLowestOctave, e.mDefaultMono, e.mDefaultPoly, e.mPPQOffset, e.mScaleFactor, (int32_t) e.mRightClickAction,
            e.mColorTheme, (int32_t) e.mEditMode, e.mCurrentLayer, e.mVisibleStep, e.mSelectedCells, e.mSelectedLowCol, e.mSelectedHighCol,
            e.mSelectedLowRow, e.mSelectedHighRow };
    }

    void applyTo (EditorState& e) const
    {
        const auto limit = [] (int32_t value, int low, int high) { return juce::jlimit (low, high, (int) value); };
        e.mKeyboardDisabled = limit (keyboardDisabled, 0, 1);
        e.mShiftReversed = limit (shiftReversed, 0, 1);
        e.mPatLayerLinked = limit (patLayerLinked, 0, 1);
        e.mShowMidiNumbers = limit (showMidiNumbers, 0, 1);
        e.mMonoProbDisplayMode = (EditorState::MonoProbDisplayMode) limit (monoProbDisplayMode, 0, EditorState::monoProbDisplayModeWeight);
        e.mMouseSense = limit (mouseSense, 1, SEQ_MOUSE_SENSE_MAX);
        e.mDefaultVelocity = limit (defaultVelocity, 0, 127);
        e.mLowestOctave = limit (lowestOctave, SEQ_BASE_OCT_LOW, SEQ_BASE_OCT_HIGH);
        e.mDefaultMono = limit (defaultMono, SEQ_PROB_OFF, SEQ_PROB_ON);
        e.mDefaultPoly = limit (defaultPoly, SEQ_PROB_OFF, SEQ_PROB_ON);
        e.mPPQOffset = limit (ppqOffset, SEQ_POS_OFFSET_MIN, SEQ_POS_OFFSET_MAX);
        e.mScaleFactor = limit (scaleFactor, SEQ_UI_SCALE_MIN, SEQ_UI_SCALE_MAX);
        e.mRightClickAction = (EditorState::mouseRightClickAction) limit (rightClickAction, 0, EditorState::cycleDown);
        if (e.mColorTheme != limit (colorTheme, 0, 2))
            e.setColorTheme (limit (colorTheme, 0, 2)); // reads or writes the file with the user's colours
        e.mEditMode = (EditorState::EditMode) limit (editMode, 0, EditorState::editingTriggers);
        e.mCurrentLayer = limit (currentLayer, 0, SEQ_MAX_LAYERS - 1);
        e.mVisibleStep = limit (visibleStep, -1, SEQ_MAX_STEPS - 1);
        e.mSelectedCells = selected != 0;
        e.mSelectedLowCol = limit (lowCol, 0, SEQ_MAX_STEPS - 1);
        e.mSelectedHighCol = limit (highCol, 0, SEQ_MAX_STEPS - 1);
        e.mSelectedLowRow = limit (lowRow, 0, SEQ_MAX_ROWS - 1);
        e.mSelectedHighRow = limit (highRow, 0, SEQ_MAX_ROWS - 1);
    }

    /** What the original does when the processor is deleted, which a host may never do here. */
    static void save (EditorState& e) { e.configSerialization (false); }

    bool operator== (const SeqEditorSettings&) const = default;
};

namespace stochas_sync
{
enum Frame : uint8_t
{
    kData = juce::webclap::protocol::firstPluginType,
    kEdit,
    kCommand,
    kHold,
    kPing,
    kSettings,
    kStatus,
    kPlayed,
    kMidi,
    kRecorded
};

using Bytes = std::vector<uint8_t>;

template <typename T>
void put (Bytes& bytes, const T& value)
{
    static_assert (std::is_trivially_copyable_v<T>);
    const auto* data = reinterpret_cast<const uint8_t*> (&value);
    bytes.insert (bytes.end(), data, data + sizeof (T));
}

/** False if there are fewer bytes. */
template <typename T>
bool take (std::span<const uint8_t>& bytes, T& value)
{
    if (bytes.size() < sizeof (T))
        return false;
    std::memcpy (&value, bytes.data(), sizeof (T));
    bytes = bytes.subspan (sizeof (T));
    return true;
}

//==============================================================================
// SequenceData has no pointers, and both sides are 32 bit WebAssembly: its bytes mean the same to both.
static_assert (std::is_trivially_copyable_v<SequenceData>);

struct DataHeader
{
    uint32_t generation, dataSize, numBlocks; // of the data. The rest are Undo's
};

struct Block
{
    uint32_t index;
    uint8_t bytes[252];
};

constexpr size_t blockSize = sizeof (Block::bytes), numBlocks = (sizeof (SequenceData) + blockSize - 1) / blockSize;

inline size_t sizeOfBlock (size_t index) { return juce::jmin (blockSize, sizeof (SequenceData) - index * blockSize); }

/** Adds the blocks in which `data` differs from `base`. Returns how many. */
inline uint32_t putBlocks (Bytes& bytes, const SequenceData& data, const SequenceData& base)
{
    uint32_t count = 0;
    const auto *from = reinterpret_cast<const uint8_t*> (&data), *other = reinterpret_cast<const uint8_t*> (&base);
    for (size_t i = 0; i < numBlocks; ++i)
    {
        if (std::memcmp (from + i * blockSize, other + i * blockSize, sizeOfBlock (i)) == 0)
            continue;
        Block block { (uint32_t) i, {} };
        std::memcpy (block.bytes, from + i * blockSize, sizeOfBlock (i));
        put (bytes, block);
        ++count;
    }
    return count;
}

/** False if the frame is damaged. */
inline bool takeBlocks (std::span<const uint8_t>& bytes, SequenceData& data, size_t count)
{
    for (Block block; count > 0; --count)
    {
        if (! take (bytes, block) || block.index >= numBlocks)
            return false;
        std::memcpy (reinterpret_cast<uint8_t*> (&data) + block.index * blockSize, block.bytes, sizeOfBlock (block.index));
    }
    return true;
}

/** The same on both sides. */
inline const SequenceData& emptyData()
{
    static const SequenceData* data = new (std::calloc (1, sizeof (SequenceData))) SequenceData();
    return *data;
}

//==============================================================================
struct Command
{
    int32_t message, layer, row; // SEQ_MIDI_NOTEON and so on, see checkforUIIncomingData()
};

struct Status
{
    int64_t randomSeed;
    int32_t playPosition[SEQ_MAX_LAYERS], pattern[SEQ_MAX_LAYERS], muted[SEQ_MAX_LAYERS], recording, playing;
};

struct MidiEvent
{
    int8_t type, channel, number, value;
};

struct RecordedNote
{
    int32_t number, velocity, length, position;
};

using Played = std::bitset<SEQ_MAX_STEPS * SEQ_MAX_ROWS>;
} // namespace stochas_sync
