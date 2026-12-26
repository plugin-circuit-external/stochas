/*
    Stochas as module.wasm: the original's processor, wrapped by the kit's plugin.cpp. STOCHAS_HEADLESS leaves out the editor, which is
    ui.wasm (editor.cpp). sync.h lists what the two exchange.
*/

#include "sync.h"

#include <wclap_juce/plugin.h>

#include <clap/plugin-features.h>

#include <atomic>

namespace
{
using namespace stochas_sync;

/** Runs on the main thread, while the audio thread may be processing. */
struct Page final : wclap_juce::PageExtension
{
    void receive (juce::AudioProcessor& processor, std::uint8_t type, const void* payload, std::size_t size) override
    {
        auto& p = static_cast<SeqAudioProcessor&> (processor);
        std::span<const uint8_t> bytes (static_cast<const uint8_t*> (payload), size);
        now = juce::Time::getMillisecondCounter();

        if (type == kEdit)
        {
            noticeLoadedState (p);
            if (uint32_t from = 0; take (bytes, from) && from == generation && ! bytes.empty() && bytes.size() % sizeof (Block) == 0
                && takeBlocks (bytes, *p.mData.getUISeqData(), bytes.size() / sizeof (Block)))
            {
                p.mData.swap();
                pageEditedState = true;
            }
        }
        else if (type == kCommand)
        {
            if (Command command {}; take (bytes, command))
                receiveCommand (command);
        }
        else if (type == kHold)
        {
            lastHold = now;
        }
        else if (type == kSettings)
        {
            if (SeqEditorSettings settings {}; take (bytes, settings))
            {
                settings.applyTo (*p.mEditorState);
                lastSettings = now;
                saveSettings = true;
            }
        }

        passCommandsOn (p);

        // Without audio, nothing else gives the page its answer. The kit runs update() after this, the latency is always 0
        if (isStopped)
            processor.updateHostDisplay (juce::AudioProcessor::ChangeDetails().withLatencyChanged (true));
    }

    void opened() override
    {
        justOpened = needsData = true;
        now = juce::Time::getMillisecondCounter();
        endHeldNotes(); // of a page that is gone
    }

    void update (juce::AudioProcessor& processor, const Sender& send) override
    {
        auto& p = static_cast<SeqAudioProcessor&> (processor);
        noticeLoadedState (p);

        if (std::exchange (justOpened, false))
        {
            const auto settings = SeqEditorSettings::of (*p.mEditorState);
            send (kSettings, &settings, sizeof (settings));
            sentPlayed.reset();
        }

        if (std::exchange (needsData, false))
            sendData (p, send);

        auto& n = p.mNotifier;
        sendPlayed (p, send);

        Status status { n.getRandomSeed(), {}, {}, {}, (int32_t) n.getRecordingState(), (int32_t) n.getPlaybackState() };
        for (int i = 0; i < SEQ_MAX_LAYERS; ++i)
        {
            status.playPosition[i] = n.getPlayPosition (i);
            status.pattern[i] = n.getCurrentPattern (i);
            status.muted[i] = n.getMuteState (i);
        }
        send (kStatus, &status, sizeof (status)); // also unchanged: the page has to know that somebody is there

        if (MidiEvent event {}; n.getMidiEventOccurred (&event.type, &event.channel, &event.number, &event.value))
            send (kMidi, &event, sizeof (event));

        for (int number, velocity, length, position; n.getCompletedMidiNote (&number, &velocity, &length, &position);)
        {
            const RecordedNote note { number, velocity, length, position };
            send (kRecorded, &note, sizeof (note));
        }
    }

    bool needsMainThread (juce::AudioProcessor&) const noexcept override
    {
        ++numBlocks;
        return hasWork;
    }

    void runMainThread (juce::AudioProcessor& processor) override
    {
        auto& p = static_cast<SeqAudioProcessor&> (processor);
        now = juce::Time::getMillisecondCounter();

        if (! held.empty() && now - lastHold > 1000)
            endHeldNotes(); // the page is gone or paused, and can't say that the user has let go

        passCommandsOn (p);

        if (saveSettings && now - lastSettings > 1000)
        {
            saveSettings = false;
            SeqEditorSettings::save (*p.mEditorState);
        }
        hasWork = ! held.empty() || ! commands.empty() || saveSettings;
    }

private:
    //==============================================================================
    void receiveCommand (const Command& command)
    {
        const auto isNote = command.message == SEQ_MIDI_NOTEON || command.message == SEQ_MIDI_NOTEOFF;
        if (isNote && ! (juce::isPositiveAndBelow (command.layer, SEQ_MAX_LAYERS) && juce::isPositiveAndBelow (command.row, SEQ_MAX_ROWS)))
            return;

        const auto it = std::find_if (held.begin(), held.end(), [&] (const auto& c) { return c.layer == command.layer && c.row == command.row; });
        if (command.message == SEQ_MIDI_NOTEON && it == held.end())
        {
            held.push_back (command);
            lastHold = now;
            commands.push_back (command);
        }
        else if (command.message == SEQ_MIDI_NOTEOFF && it != held.end())
        {
            held.erase (it);
            commands.push_back (command);
        }
        else if (command.message == SEQ_REFRESH_MAP_MSG || command.message == SEQ_SET_RECORD_MODE || command.message == SEQ_SET_PLAY_START_STOP)
        {
            commands.push_back (command);
        }
        hasWork = true;
    }

    void endHeldNotes()
    {
        for (const auto& note : held)
            commands.push_back ({ SEQ_MIDI_NOTEOFF, note.layer, note.row });
        held.clear();
        hasWork = true;
    }

    /** To the audio thread. While the host doesn't process, nobody would act on them: then it is done here. */
    void passCommandsOn (SeqAudioProcessor& p)
    {
        if (const auto blocks = numBlocks.load(); blocks != lastBlocks || p.getSampleRate() <= 0.0) // not activated yet
        {
            lastBlocks = blocks;
            lastBlockTime = now;
        }
        isStopped = now - lastBlockTime >= 300;

        if (isStopped)
        {
            // A block that starts now is silent instead of waiting. One that has just ended has done it
            const juce::ScopedLock lock (p.getCallbackLock());
            if (numBlocks.load() == lastBlocks)
            {
                std::vector<Command> all;
                for (int message, layer, row; p.mIncomingData.readFromFifo (&message, &layer, &row);)
                    all.push_back ({ message, layer, row });
                all.insert (all.end(), commands.begin(), commands.end());
                commands.clear();

                for (const auto& command : all)
                {
                    if (command.message == SEQ_MIDI_NOTEOFF)
                        commands.push_back (command); // it may have been playing when the audio stopped
                    else if (command.message != SEQ_MIDI_NOTEON) // nobody hears it, and it must not come later
                        p.mIncomingData.addToFifo (command.message, command.layer, command.row);
                    p.handleUIWhileStopped();
                }
                return;
            }
        }

        while (! commands.empty() && p.mIncomingData.addToFifo (commands.front().message, commands.front().layer, commands.front().row))
            commands.erase (commands.begin());
    }

    //==============================================================================
    /** The processor marks it for its editor, which isn't here. */
    void noticeLoadedState (SeqAudioProcessor& p)
    {
        if (p.mNotifier.doesUINeedUpdate())
        {
            ++generation;
            needsData = true;
        }
    }

    void sendData (SeqAudioProcessor& p, const Sender& send)
    {
        Bytes blocks, bytes;
        const auto& data = *p.mData.getAudSeqData();
        const auto count = putBlocks (blocks, data, emptyData());
        putBlocks (blocks, *p.mData.getUndoSeqData(), data);
        put (bytes, DataHeader { generation, sizeof (SequenceData), count });
        bytes.insert (bytes.end(), blocks.begin(), blocks.end());
        send (kData, bytes.data(), bytes.size());
    }

    /** Only the layer that the editor shows. */
    void sendPlayed (SeqAudioProcessor& p, const Sender& send)
    {
        const auto layer = p.mEditorState->getCurrentLayer();
        if (p.mNotifier.getPlayPosition (layer) < 0)
            return;

        Played played;
        for (int step = 0; step < SEQ_MAX_STEPS; ++step)
            for (int row = 0; row < SEQ_MAX_ROWS; ++row)
                if (p.getStepPlayedState (layer, step, row))
                    played.set ((size_t) (step * SEQ_MAX_ROWS + row));

        if (played == sentPlayed && layer == sentLayer)
            return;
        sentPlayed = played;
        sentLayer = layer;
        Bytes bytes;
        put (bytes, (uint32_t) layer);
        put (bytes, played);
        send (kPlayed, bytes.data(), bytes.size());
    }

    std::vector<Command> commands, held; // not passed on yet, and the notes whose play button is down
    Played sentPlayed;
    int sentLayer = -1;
    uint32_t generation = 1;
    mutable std::atomic<uint32_t> numBlocks { 0 }; // counted by the audio thread
    std::atomic<bool> hasWork { false };
    uint32_t lastBlocks = 0;
    juce::uint32 now = 0, lastBlockTime = 0, lastHold = 0, lastSettings = 0;
    bool justOpened = false, needsData = false, saveSettings = false, isStopped = false;
};
} // namespace

std::unique_ptr<wclap_juce::PageExtension> wclap_juce::createPageExtension() { return std::make_unique<Page>(); }

const wclap_juce::PluginInfo& wclap_juce::getPluginInfo()
{
    static const char* const features[] = { CLAP_PLUGIN_FEATURE_NOTE_EFFECT, "sequencer", "stochastic", nullptr }; // the original's

    static const PluginInfo info {
        "org.surge-synth-team.stochas",
        "Stochas",
        "Surge Synth Team",
        "https://stochas.org",
        JucePlugin_VersionString,
        "Probabilistic polyrhythmic step sequencer",
        features,
        "/ui/index.html",
        SEQ_SIZE_MAIN_W,
        SEQ_SIZE_MAIN_H
    };

    return info;
}
