/*
    Stochas's editor as ui.wasm.

    The original editor runs on the original's processor, which never processes audio here. The kit's bridge carries the parameters. The
    rest is the glue in this file, see sync.h:

      - receiveFrame() brings the pattern data and what the audio thread tells its editor through SeqProcessorNotifier
      - sendEdits() takes what the editor sends to the audio thread through a SeqFifo, and finds what has changed in the data

    The exports at the end are called from webclap-ui.js.
*/

#include <emscripten.h>

#include <wclap_juce/editor.h>
#include <wclap_juce/editor_bridge.h>

#include "WebFonts.h"
#include "sync.h"

#include <deque>

EM_JS (void, wclap_js_send, (const void* data, int size), {
    const host = Module["webclapHost"];
    if (host && host.send) host.send (HEAPU8.slice (data, data + size));
});

namespace
{
using namespace stochas_sync;

/** Doesn't play. */
struct StandIn final : SeqAudioProcessor
{
    bool getStepPlayedState (int layer, int position, int row) override
    {
        return layer == playedLayer && played.test ((size_t) (position * SEQ_MAX_ROWS + row));
    }

    void setStateInformation (const void*, int) override {} // the module sends the data itself, with everything a state lacks

    Played played;
    int playedLayer = -1;
};

struct App
{
    std::unique_ptr<juce::ScopedJuceInitialiser_GUI> juce;
    std::unique_ptr<StandIn> processor;
    std::unique_ptr<juce::webclap::ProcessorBridge> bridge;
    std::unique_ptr<juce::AudioProcessorEditor> editor;

    std::unique_ptr<SequenceData> known; // the module's data, once it has sent it
    uint32_t generation = 0;             // of it
    bool dataChanged = false;
    SeqEditorSettings knownSettings {};
    bool settingsReceived = false, outdated = false; // outdated: the editor must be made again
    std::deque<RecordedNote> recorded;
    int numHeld = 0; // play buttons that are down

    double now = 0.0, startTime = -1.0, lastStatus = 0.0, lastPing = 0.0, lastHold = 0.0; // ms, of the page's frames
    int scale = 100;
    juce::Rectangle<int> windowSize;
    double pixelRatio = 1.0;
};

App* app = nullptr;

void sendToHost (const void* data, size_t size) { wclap_js_send (data, (int) size); }

//==============================================================================
void reportSize()
{
    // With the UI scale
    if (const auto size = app->editor->getPeer()->getBounds().withZeroOrigin(); size != app->windowSize)
    {
        app->windowSize = size;
        app->bridge->sendResize (size.getWidth(), size.getHeight());
    }
}

void createEditor()
{
    auto& p = *app->processor;

    if (app->editor != nullptr)
    {
        p.editorBeingDeleted (app->editor.get()); // as a plugin wrapper does
        app->editor.reset();
    }

    app->editor.reset (p.createEditorIfNeeded());
    app->editor->setTopLeftPosition (0, 0);
    app->scale = p.mEditorState->getScaleFactor();
    juce::webclap::setDesktop (SEQ_SIZE_MAIN_W * app->scale / 100, SEQ_SIZE_MAIN_H * app->scale / 100, app->pixelRatio);

    app->editor->addToDesktop (0);
    app->editor->setVisible (true);
    app->windowSize = {};
    reportSize();
}

void followSize()
{
    if (const auto scale = app->processor->mEditorState->getScaleFactor(); scale != app->scale)
    {
        // JUCE has kept the window's size and changed the editor's. It is the other way round in a plugin
        app->scale = scale;
        app->editor->setSize (SEQ_SIZE_MAIN_W, SEQ_SIZE_MAIN_H);
        app->editor->getPeer()->updateBounds();
    }

    reportSize();
}

//==============================================================================
void receiveData (std::span<const uint8_t> bytes)
{
    auto& buffer = app->processor->mData;
    DataHeader header {};
    auto data = std::make_unique<SequenceData> (emptyData());
    if (! take (bytes, header) || header.dataSize != sizeof (SequenceData) || ! takeBlocks (bytes, *data, header.numBlocks))
        return;

    *buffer.getUISeqData() = *data;
    buffer.swap();
    if (bytes.size() % sizeof (Block) == 0 && takeBlocks (bytes, *data, bytes.size() / sizeof (Block)))
        *buffer.getUndoSeqData() = *data;

    if (app->known == nullptr)
        app->known = std::make_unique<SequenceData>();
    *app->known = *buffer.getAudSeqData();
    app->generation = header.generation;

    // The new data replaces what has been edited before it came
    std::vector<Command> commands;
    for (int message, layer, row; app->processor->mIncomingData.readFromFifo (&message, &layer, &row);)
        if (message != SEQ_NOTIFY_HOST)
            commands.push_back ({ message, layer, row });
    for (const auto& c : commands)
        app->processor->mIncomingData.addToFifo (c.message, c.layer, c.row);
    app->dataChanged = false;

    app->processor->mNotifier.uiNeedsUpdate();
}

void receiveFrame (juce::uint8 type, const juce::uint8* payload, size_t size)
{
    auto& p = *app->processor;
    auto& n = p.mNotifier;
    std::span<const uint8_t> bytes (payload, size);

    if (type == kData)
    {
        receiveData (bytes);
    }
    else if (type == kSettings)
    {
        if (SeqEditorSettings settings {}; take (bytes, settings))
        {
            settings.applyTo (*p.mEditorState);
            app->knownSettings = SeqEditorSettings::of (*p.mEditorState);
            app->settingsReceived = true;
            app->outdated = app->editor != nullptr; // it came late: the host has only now started the module
        }
    }
    else if (type == kStatus)
    {
        if (Status s {}; take (bytes, s))
        {
            for (int i = 0; i < SEQ_MAX_LAYERS; ++i)
            {
                n.setPlayPosition (i, s.playPosition[i]);
                n.setCurrentPattern (i, s.pattern[i]);
                n.setMuteState (i, s.muted[i] != 0);
            }
            n.setRandomSeed (s.randomSeed);
            n.setRecordingState ((SeqProcessorNotifier::PlayRecordState) s.recording);
            n.setPlaybackState ((SeqProcessorNotifier::PlayRecordState) s.playing);
            app->lastStatus = app->now;
        }
    }
    else if (type == kPlayed)
    {
        if (uint32_t layer = 0; take (bytes, layer) && take (bytes, p.played))
            p.playedLayer = (int) layer;
    }
    else if (type == kMidi)
    {
        if (MidiEvent e {}; take (bytes, e))
            n.setMidiEventOccurred (e.type, e.channel, e.number, e.value);
    }
    else if (type == kRecorded)
    {
        if (RecordedNote note {}; take (bytes, note) && juce::isPositiveAndBelow (note.number, 128) && juce::isPositiveAndBelow (note.velocity, 128)
                && juce::isPositiveAndBelow (note.length, SEQ_MAX_STEPS) && juce::isPositiveAndBelow (note.position, SEQ_MAX_STEPS))
            app->recorded.push_back (note);
    }
}

//==============================================================================
void sendData()
{
    if (! app->dataChanged || app->known == nullptr)
        return;

    app->dataChanged = false;
    const auto& data = *app->processor->mData.getAudSeqData();
    Bytes bytes;
    put (bytes, app->generation);
    if (putBlocks (bytes, data, *app->known) == 0)
        return;
    app->bridge->sendPluginFrame (kEdit, bytes.data(), bytes.size());
    *app->known = data;
}

/** Also after every mouse and key event: the editor's fifo has 15 places. */
void sendEdits()
{
    auto& p = *app->processor;

    for (Command c {}; p.mIncomingData.readFromFifo (&c.message, &c.layer, &c.row);)
    {
        if (c.message == SEQ_NOTIFY_HOST)
        {
            app->dataChanged = true;
            continue;
        }

        sendData(); // what the command is about
        app->bridge->sendPluginFrame (kCommand, &c, sizeof (c));

        if (c.message == SEQ_MIDI_NOTEON)
        {
            ++app->numHeld;
            app->lastHold = app->now;
        }
        else if (c.message == SEQ_MIDI_NOTEOFF)
        {
            app->numHeld = juce::jmax (0, app->numHeld - 1);
        }
    }

    sendData();

    if (const auto settings = SeqEditorSettings::of (*p.mEditorState); app->settingsReceived && settings != app->knownSettings)
    {
        app->knownSettings = settings;
        app->bridge->sendPluginFrame (kSettings, &settings, sizeof (settings));
    }
}

void keepInTouch()
{
    if (app->numHeld > 0 && app->now - app->lastHold > 250.0)
    {
        app->bridge->sendPluginFrame (kHold, nullptr, 0);
        app->lastHold = app->now;
    }

    if (app->now - juce::jmax (app->lastStatus, app->lastPing) > 200.0)
    {
        app->bridge->sendPluginFrame (kPing, nullptr, 0);
        app->lastPing = app->now;
    }

    // The editor takes them 30 times a second. While the page is in the background, they wait here
    for (int i = 0; i < 4 && ! app->recorded.empty(); ++i)
    {
        const auto note = app->recorded.front();
        app->recorded.pop_front();
        app->processor->mNotifier.addCompletedMidiNote (note.number, note.velocity, note.length, note.position);
    }
}
} // namespace

extern "C"
{
EMSCRIPTEN_KEEPALIVE void wclap_ui_set_screen (int width, int height)
{
    juce::webclap::setScreenSize (width, height);
}

EMSCRIPTEN_KEEPALIVE int wclap_ui_init (double pixelRatio)
{
    if (app != nullptr)
        return 1;

    app = new App();
    app->pixelRatio = pixelRatio;

    juce::webclap::registerFont (WebFonts::DejaVuSans_ttf, (size_t) WebFonts::DejaVuSans_ttfSize, true);
    juce::webclap::registerFont (WebFonts::DejaVuSansBold_ttf, (size_t) WebFonts::DejaVuSansBold_ttfSize);
    juce::webclap::setDesktop (16, 16, pixelRatio);

    app->juce = std::make_unique<juce::ScopedJuceInitialiser_GUI>();
    app->processor = std::make_unique<StandIn>();
    app->bridge = std::make_unique<juce::webclap::ProcessorBridge> (*app->processor, sendToHost);
    app->bridge->sendStateChange = [] { return true; }; // sendEdits() does it
    app->bridge->onPluginFrame = receiveFrame;
    app->bridge->sendHello();
    return 1;
}

/** Returns the number of dirty rectangles to copy to the canvas. */
EMSCRIPTEN_KEEPALIVE int wclap_ui_frame (double timeMs)
{
    if (app == nullptr)
        return 0;

    app->now = timeMs;
    if (app->startTime < 0)
        app->startTime = timeMs;

    // Without an answer from the module after a second, it shows the defaults
    if (app->editor == nullptr)
    {
        if ((app->bridge->getSnapshotsReceived() > 0 && app->settingsReceived && app->known != nullptr) || timeMs - app->startTime > 1000.0)
            createEditor();
    }
    else if (std::exchange (app->outdated, false))
    {
        createEditor();
    }

    const auto changed = juce::webclap::tick (timeMs);

    if (app->editor != nullptr)
    {
        followSize();
        sendEdits();
    }
    keepInTouch();

    app->bridge->flush();
    return changed ? (int) juce::webclap::getDirtyRects().size() : 0;
}

EMSCRIPTEN_KEEPALIVE void wclap_ui_set_desktop (int width, int height, double pixelRatio)
{
    if (app != nullptr)
        app->pixelRatio = pixelRatio;

    juce::webclap::setDesktop (width, height, pixelRatio);
}

EMSCRIPTEN_KEEPALIVE const uint8_t* wclap_ui_framebuffer() { return juce::webclap::getFramebuffer(); }
EMSCRIPTEN_KEEPALIVE int wclap_ui_framebuffer_width()      { return juce::webclap::getFramebufferWidth(); }
EMSCRIPTEN_KEEPALIVE int wclap_ui_framebuffer_height()     { return juce::webclap::getFramebufferHeight(); }

/** x, y, width, height per rectangle, physical pixels. */
EMSCRIPTEN_KEEPALIVE const int* wclap_ui_dirty_rects()
{
    return reinterpret_cast<const int*> (juce::webclap::getDirtyRects().data());
}

EMSCRIPTEN_KEEPALIVE void wclap_ui_mouse (int type, float x, float y, int buttons, int modifiers)
{
    juce::webclap::mouse ((juce::webclap::MouseEventType) type, x, y, buttons, modifiers);
    if (app != nullptr && app->editor != nullptr)
        sendEdits();
}

EMSCRIPTEN_KEEPALIVE int wclap_ui_wheel (float x, float y, float deltaX, float deltaY, int isSmooth, int modifiers)
{
    return juce::webclap::wheel (x, y, deltaX, deltaY, isSmooth != 0, modifiers) ? 1 : 0;
}

EMSCRIPTEN_KEEPALIVE int wclap_ui_key (int isDown, int keyCode, int textCharacter, int modifiers)
{
    const auto used = juce::webclap::key (isDown != 0, keyCode, (juce::juce_wchar) textCharacter, modifiers);
    if (app != nullptr && app->editor != nullptr)
        sendEdits();
    return used ? 1 : 0;
}

EMSCRIPTEN_KEEPALIVE void wclap_ui_focus (int hasFocus) { juce::webclap::focus (hasFocus != 0); }

EMSCRIPTEN_KEEPALIVE void wclap_ui_clipboard (const char* utf8)
{
    juce::webclap::setClipboardText (juce::String::fromUTF8 (utf8));
}

/** A protocol frame from the DSP side (relayed by the host). */
EMSCRIPTEN_KEEPALIVE void wclap_ui_receive (const uint8_t* data, int size)
{
    if (app != nullptr)
        app->bridge->receive (data, (size_t) size);
}

/** Parameter list as JSON, for test hosts that have no DSP module to ask. Not part of the protocol. */
EMSCRIPTEN_KEEPALIVE const char* wclap_ui_describe()
{
    static std::string json;

    if (app == nullptr)
        return "[]";

    juce::Array<juce::var> list;

    for (auto* parameter : app->processor->getParameters())
    {
        auto* object = new juce::DynamicObject();
        object->setProperty ("id", (juce::int64) juce::webclap::ProcessorBridge::clapIdFor (*parameter));
        object->setProperty ("name", parameter->getName (64));
        object->setProperty ("value", parameter->getValue());
        object->setProperty ("text", parameter->getCurrentValueAsText());
        list.add (juce::var (object));
    }

    json = juce::JSON::toString (juce::var (list), true).toStdString();
    return json.c_str();
}

/** Display text for a normalised value, for the same test hosts. */
EMSCRIPTEN_KEEPALIVE const char* wclap_ui_value_text (uint32_t clapId, double value)
{
    static std::string text;

    if (app == nullptr)
        return "";

    if (auto* parameter = app->bridge->findParameter (clapId))
        text = parameter->getText ((float) value, 32).toStdString();
    else
        text.clear();

    return text.c_str();
}
}
