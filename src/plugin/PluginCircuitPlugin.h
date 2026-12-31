#pragma once
// The Plugin Circuit host plugin (CLAP; wrapped as VST3/AU/standalone by clap-wrapper).
//
// One inner WCLAP at a time. Threading:
//  - The main thread owns `current_` and is the only writer. It swaps it under `innerLock_`.
//  - The audio thread try-locks `innerLock_` per block (never blocks); if the main thread holds it
//    for a swap, that block passes audio through. start/stop_processing of the inner plugin always
//    happen on the audio thread (`audioStarted_`), except when the outer plugin isn't processing.
//  - A load goes from the main thread to a loader thread of its own and back:
//      none --startLoad()--> running (load_; the loader thread owns load_->job: fetch, download, verify, extract, compile)
//           --the thread ends--> done --housekeeping()--> finishLoad(): create, activate, apply the state, swapIn() --> none
//    The newest state or patch wins: it calls dropLoad() first, whatever it needs itself (a load, the plugin that is
//    there, none). A dropped load's result is never used; droppedLoads_ keeps it until its thread has ended.
//    A session saved while it runs holds LoadJob::saveAs, and missingState_ after it failed: what was asked for, unchanged.
//  - The main thread applies states, swaps, frees plugins and alone touches the editor. But some DAWs set up and render
//    on a thread of their own, against CLAP's rules (reported for GarageBand and VST3 hosts; clap-wrapper passes it on).
//    So `mainWork_` guards `current_` and all this against such calls (DawCall), and a state from another thread is
//    handed to the main one (handedState_). If that doesn't come within kMainWait, as it waits for that thread itself,
//    the calling thread does the work, unless an editor is open on another one (mayWork()). What the DAW asks for often
//    doesn't wait for that work: latency_, tailSamples_, macroValues_, macros_ (macrosInUse_).
//  - A bounce must not start without the plugin. A session's state waits for its load when nothing has to be downloaded
//    (openWait: a module that isn't in the compile cache can take minutes). In offline mode (clap.render) every
//    main-thread call that can meet a running load finishes it (renderWait), as the main thread may be blocked while
//    the DAW renders; process() waits meanwhile, until the plugin is swapped in, and for a swap. Never in realtime mode.
#include "api/SettingsSchema.h"
#include "core/BridgeLog.h"
#include "core/Catalog.h"
#include "core/InnerHost.h"
#include "core/PackageCache.h"
#include "core/ParamTable.h"
#include "plugin/Gestures.h"
#include "plugin/LoadWait.h"
#include "plugin/Macros.h"
#include "plugin/Notes.h"
#include "plugin/StateCodec.h"

#include <Workbench.h> // the breadboard repo's

#include <choc/containers/choc_SingleReaderSingleWriterFIFO.h>
#include <choc/containers/choc_Value.h>
#include <clap/clap.h>

#include <array>
#include <bitset>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <atomic>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <unordered_map>

#if defined(__APPLE__)
#	include <pthread.h>
#endif

namespace plugincircuit {

class Editor;
class Api;

// What a DAW track takes: one plugin for each
enum class Kind : uint8_t { Effect, Instrument, Midi };

class PluginCircuitPlugin final : private breadboard::Workbench::Instance {
public:
	static const clap_plugin_descriptor descriptors[3]; // by Kind

	PluginCircuitPlugin(const clap_host *host, Kind kind);
	~PluginCircuitPlugin();
	const clap_plugin *clapPlugin() const { return &plugin_; }

	// ---- called by the editor / UI bridge (main thread) ----
	// Adds the plugin's stores, commands and streams to the page's API (src/plugin/PluginApi.cpp).
	void registerApi(Api &api);
	// A plugin that stopped, or that the session misses, comes back with its state. `defaults`: a stopped one without.
	void uiLoad(const std::string &pluginId, const std::string &sha256, bool defaults = false);
	void uiUnload();
	void uiTouched() { touched_.store(true, std::memory_order_relaxed); } // a click or a key in the plugin's own window
	// The Build view (src/plugin/PluginBuild.cpp): its page writes and compiles a patch, which loads like any plugin.
	choc::value::Value buildRequest(const std::string &command, const choc::value::ValueView &args);
	bool patchLoaded() const { return current_ && current_->patch; }
	bool hasDraft() const { return !patch_.draft.empty(); }
	void openBuild(breadboard::PageWindow *window) { buildWindow_ = window; } // the page's hello lets agents in
	void closeBuild() {
		workbench_.close();
		buildWindow_ = nullptr;
	}
	void serveAgent() { workbench_.serveAgent(); }
	void showSound(bool on) { showSound_.store(on, std::memory_order_relaxed); } // the page draws it
	// A value from our UI for a macro (normalized) or an inner parameter, with its gesture phase (docs/MESSAGING.md).
	void uiEdit(bool macro, uint32_t id, double value, Phase phase);
	void uiNote(int16_t key, double velocity, bool on); // on-screen keyboard
	void uiAllNotesOff(); // releases every note the UI still holds (editor closed or hidden, plugin swapped)
	void uiMapMacro(uint32_t slot, clap_id paramId, double minValue, double maxValue, bool add);
	void uiUnmapMacro(uint32_t slot, int64_t paramId); // -1 clears all targets
	void uiRenameMacro(uint32_t slot, const std::string &name);
	void uiAutoMap();
	void uiSetTransport(bool playing); // the fallback transport, used only when the host sends none
	Kind kind() const { return kind_; }
	const char *kindName() const { return kind_ == Kind::Instrument ? "synth" : kind_ == Kind::Midi ? "midi" : "effect"; }
	bool fits(const std::string &catalogType) const; // whether this track can use such a plugin
	// DSP load, as JUCE's AudioProcessLoadMeasurer: the time a block took over the block's real-time duration. The
	// audio thread only adds to these (relaxed atomics, no lock); the settings page reads deltas ~10 times a second.
	struct Performance {
		std::atomic<uint64_t> blocks{0};
		std::atomic<uint64_t> overBudget{0};   // blocks slower than real time: the device would have underrun
		std::atomic<uint64_t> loadPpmSum{0};   // sum of each block's load, in millionths
		std::atomic<uint32_t> peakPpm{0};      // highest load since the last read (the reader resets it)
		std::atomic<uint32_t> blockFrames{0};  // the last block's size
	};
	Performance performance;
	// A WCLAP's request_resize from a non-main thread, handed to the editor's main-thread tick: (w << 32 | h), 0 = none.
	// Kept here, not in the Editor, which the main thread may destroy meanwhile.
	std::atomic<uint64_t> pendingInnerResize{0};
	// On macOS there is only one. Elsewhere it's the one that created us; if that has ended, another may have its id.
	bool isMainThread() const {
#if defined(__APPLE__)
		return pthread_main_np();
#else
		return std::this_thread::get_id() == mainThreadId_;
#endif
	}
	// The only one that may touch our window: on Windows and Linux whichever opened it, and that lives as long.
	bool isEditorThread() const {
#if defined(__APPLE__)
		return pthread_main_np();
#else
		return std::this_thread::get_id() == editorThread_.load();
#endif
	}
	double sampleRate() const { return sampleRate_; }
	InnerPlugin *innerForGui(); // main thread: the current inner plugin, or nullptr
	std::string currentPackageSha() const { return current_ ? current_->meta.sha256 : std::string(); } // main thread
	void packagesChanged() { installedAt_ = {}; ++cacheVersion_; stateVersion_++; } // main thread: packages deleted
	bool requestHostResize(uint32_t w, uint32_t h); // false: the host refused, keep the current size
	std::string about() const; // main thread, for a tester's report: the DAW, what is loaded
	void housekeeping(); // main thread: finish loads, free retired objects

private:
	struct EventBuffer {
		std::vector<uint8_t> storage;
		std::vector<uint32_t> offsets;
		clap_input_events list;
		void clear() { storage.clear(); offsets.clear(); }
		void push(const clap_event_header *e);
	};
	struct StateValues {
		EventBuffer values;
		std::atomic<bool> taken{false};
	};
	struct Slot {
		std::unique_ptr<InnerPlugin> inner;
		CatalogPlugin meta;
		PackageCache::InUse inUse; // the package can't be deleted while it's loaded
		// The parameter table (core/ParamTable.h): published here, read on the audio thread through this pointer.
		std::atomic<ParamTable *> params{nullptr};
		std::unique_ptr<ParamTable> ownedParams;
		std::atomic<bool> started{false}; // inner start_processing done (audio thread)
		bool patch = false;               // from the Build view, not the catalog
		// main thread, under mainWork_
		std::shared_ptr<const HostState> good; // the last whole state: the session's, or what was saved. For when it can't save
		std::shared_ptr<const HostState> kept; // saved in place of its own until something is changed (changed_): the session's
		bool refused = false;                  // the plugin didn't take `good`, the session's; else `kept` is there as it was started without, by hand
		bool retried = false;                  // it had stopped before
		bool cantSave = false;                 // reported once
		// A state's parameter values, for a plugin that is processing: the audio thread gives them to it before its next
		// block. The table has them at once; a save meanwhile takes them from there.
		std::atomic<StateValues *> stateValues{nullptr};
		std::unique_ptr<StateValues> ownedStateValues; // main thread
		bool waits() const { return ownedStateValues && !ownedStateValues->taken.load(std::memory_order_acquire); }
	};
	enum class Status { Empty, Fetching, Downloading, Compiling, Ready, Missing, Error };

	struct LoadJob {
		std::string pluginId, sha256;
		std::shared_ptr<const HostState> state; // apply after load
		std::shared_ptr<const std::vector<uint8_t>> patch; // the module of a patch: nothing to fetch
		std::string patchSource, patchName;
		// results
		std::shared_ptr<WclapModule> module;
		CatalogPlugin meta;
		PackageCache::InUse inUse;
		std::string error;
		bool missing = false; // the plugin can't be fetched: keep its state
		bool denied = false;  // for want of a valid invite
		// main thread: what a session saved meanwhile holds; the state above, or a plugin just picked. Goes with the load.
		std::shared_ptr<const HostState> saveAs;
		std::shared_ptr<const HostState> setAside; // the start with default settings: Slot::kept
		bool retried = false;
	};

	struct Load {
		LoadJob job;                      // the loader thread's until `done`, then the main thread's
		std::atomic<bool> dropped{false}; // the main thread tells the loader: nobody wants it any more
		Awaited done;
		std::thread thread;
		bool reportedLate = false;        // main thread
		bool here = false;                // main thread: nothing has to be downloaded
	};
	struct HandedState {
		HostState state;
		Awaited applied;
	};
	// Recursive. Its last unlock tells the DAW of a new latency or a needed restart: the DAW may answer by calling us on
	// another thread, which would wait for this one.
	class WorkMutex {
	public:
		explicit WorkMutex(PluginCircuitPlugin &p) : plugin_(p) {}
		void lock() { mutex_.lock(), entered(); }
		bool try_lock() { return mutex_.try_lock() && entered(); }
		bool try_lock_for(std::chrono::milliseconds time) { return mutex_.try_lock_for(time) && entered(); }
		void unlock();
		bool heldHere() const { return owner_.load(std::memory_order_relaxed) == std::this_thread::get_id(); } // any thread, no wait

	private:
		PluginCircuitPlugin &plugin_;
		std::recursive_timed_mutex mutex_;
		bool entered() {
			owner_.store(std::this_thread::get_id(), std::memory_order_relaxed);
			return ++depth_;
		}
		int depth_ = 0;
		std::atomic<std::thread::id> owner_{};
	};
	// Around the DAW's calls that may come on any thread. The main thread's own work (housekeeping) doesn't wait for one:
	// it comes again.
	struct DawCall {
		explicit DawCall(PluginCircuitPlugin &p) : plugin(p) { plugin.mainWork_.lock(); }
		~DawCall() {
			plugin.mainWork_.unlock();
			if (!plugin.isMainThread()) plugin.host_->request_callback(plugin.host_);
		}
		PluginCircuitPlugin &plugin;
	};

	struct UiEvent {
		enum Kind : uint8_t { Macro, Param, NoteOn, NoteOff } kind;
		Phase phase;
		uint32_t id;
		double value;
		uint32_t state = 0; // stateCount_ when it was made: a state loaded later replaces it
	};

	// CLAP plugin
	bool init();
	void destroy();
	bool activate(double sampleRate, uint32_t minFrames, uint32_t maxFrames);
	void deactivate();
	bool startProcessing();
	void stopProcessing();
	void reset();
	clap_process_status process(const clap_process *process); // measures the DSP load around processBlock()
	const void *getExtension(const char *id);
	void onMainThread();

	// extensions
	uint32_t audioPortsCount(bool isInput) const;
	bool audioPortsGet(uint32_t index, bool isInput, clap_audio_port_info *info) const;
	uint32_t notePortsCount(bool isInput) const;
	bool notePortsGet(uint32_t index, bool isInput, clap_note_port_info *info) const;
	bool paramsGetInfo(uint32_t index, clap_param_info *info) const;
	bool paramsGetValue(clap_id id, double *value) const;
	bool paramsValueToText(clap_id id, double value, char *display, uint32_t size) const;
	bool paramsTextToValue(clap_id id, const char *display, double *value) const;
	void paramsFlush(const clap_input_events *in, const clap_output_events *out);
	bool stateSave(const clap_ostream *stream);
	bool stateLoad(const clap_istream *stream);
	uint32_t latencyGet() const { return latency_.load(); }
	bool renderSet(clap_plugin_render_mode mode);
	void onTimer(clap_id timerId);
	void stopEditorTimer();

	// internals
	void applyState(HostState newest);  // main thread
	bool mayWork() const { return !editor_ || isEditorThread(); } // under mainWork_
	void readLatency() { latency_ = current_ ? current_->inner->latency() : 0; } // under mainWork_
	void takeHandedState();             // main thread: applies what another one left
	void dropHandedState();
	void startLoad(LoadJob job);        // main thread: instead of a running one; a plugin picked by hand doesn't replace it
	void dropLoad();                    // main thread
	void runLoad(Load &load);           // the loader thread
	void loaderStatus(const Load &load, Status s, const std::string &message); // the loader thread: unless it's dropped
	bool waitForLoad(LoadWait &limit);  // main thread: finishes what loads; false if it still does
	void waitForLoadToRender();         // main thread, offline mode
	void waitInProcess() const;         // the thread that renders, offline mode
	void latencyMayHaveChanged();
	void finishLoad(std::unique_ptr<LoadJob> job);
	void swapIn(std::unique_ptr<Slot> slot);
	void dropCurrent(); // main thread: no plugin plays from here on
	void loadFailed(LoadJob &job, bool missing); // keeps the session's state
	void loadPatch(std::string source, std::string name, std::vector<uint8_t> module);
	std::vector<size_t> patchControls() const; // the loaded patch's parameters a user can turn, as table indices
	choc::value::Value pollBuild(const choc::value::ValueView &args);
	choc::value::Value describeInterface() const;
	void publishMacros(MacroMap map);
	void applyHostState(Slot &slot, const HostState &state, bool tellDaw = true);
	HostState currentState(); // what a save writes of the plugin that is there, or of none
	// The plugin says that something is different. Only what the user did in our window counts, else it does that by itself
	// (an LFO, a meter): Slot::kept would be gone without anybody touching anything. Any thread
	void noteReport() { if (touched_.load(std::memory_order_relaxed)) noteChange(); }
	void noteChange() { changed_.store(true, std::memory_order_relaxed); } // the user changed something: Slot::kept has had its day
	void giveStateValues(Slot &slot); // the thread that processes
	void setStateValues(Slot &slot, std::unique_ptr<StateValues> values); // main thread; or none
	InnerHostCallbacks makeInnerCallbacks();
	// drainUi: macro/param/gesture UI events; drainNotes: UI notes (only real process blocks, never params flush)
	void translateEvents(const clap_input_events *in, Slot *slot, const MacroMap *map, bool drainUi, bool drainNotes);
	void passThrough(const clap_process *process);
	void sendNote(const clap_event_header *h); // from a MIDI effect to the DAW
	void endSentNotes();
	// for the workbench
	choc::value::Value describe() const override;
	std::string turn(const std::string &control, std::optional<double> value) override;
	void play(uint32_t key, bool on) override { uiNote(int16_t(key), 0.8, on); }
	bool takesNotes() const override { return kind_ != Kind::Effect; }
	std::string pageAway() const override;
	void lockInner();
	void unlockInner() { innerLock_.clear(std::memory_order_release); }
	void setStatus(Status s, std::string message = {});
	void markDirty();

	clap_plugin plugin_;
	const clap_host *host_;
	const Kind kind_;
	const bool silentOutput_; // clap-wrapper's AU takes the sample rate from an audio output, so a MIDI effect needs one there
	bool hasAudioPort(bool input) const { return input ? kind_ == Kind::Effect : kind_ != Kind::Midi || silentOutput_; }
	const clap_host_params *hostParams_ = nullptr;
	const clap_host_state *hostState_ = nullptr;
	const clap_host_latency *hostLatency_ = nullptr;
	const clap_host_tail *hostTail_ = nullptr;
	// The WCLAP's tail, for the DAW's clap.tail (read on main and audio threads). tailNotify_: tell the DAW on the next
	// block (clap_host_tail.changed is [audio-thread]); tailDirty_: the WCLAP said its tail changed, re-read it there.
	std::atomic<uint32_t> tailSamples_{0};
	std::atomic<bool> tailNotify_{false}, tailDirty_{false};
	// The last status the WCLAP returned: if it allows sleeping, UI input asks the DAW to process again.
	std::atomic<int32_t> lastStatus_{CLAP_PROCESS_CONTINUE};
	void wakeIfSleeping() {
		if (lastStatus_.load(std::memory_order_relaxed) != CLAP_PROCESS_CONTINUE) host_->request_process(host_);
	}
	const clap_host_gui *hostGui_ = nullptr;
	const clap_host_timer_support *hostTimer_ = nullptr;
	const clap_host_log *hostLog_ = nullptr;
	clap_id housekeepingTimer_ = CLAP_INVALID_ID, editorTimer_ = CLAP_INVALID_ID;

	// The WCLAP's latency, read when it may have changed. latencyChanged_: read it again and tell the DAW (WorkMutex).
	std::atomic<uint32_t> latency_{0};
	std::atomic<bool> latencyChanged_{false};

	// audio config
	bool active_ = false;
	std::atomic<bool> processing_{false};
	clap_process_status processBlock(const clap_process *p);
	std::thread::id mainThreadId_ = std::this_thread::get_id(); // set again in init(), which CLAP calls on the main thread
	double sampleRate_ = 48000;
	uint32_t minFrames_ = 1, maxFrames_ = 4096;

	// inner plugin
	std::atomic_flag innerLock_ = ATOMIC_FLAG_INIT;
	Slot *current_ = nullptr;      // main thread writes (under lock), audio thread reads (under lock)
	Slot *audioStarted_ = nullptr; // audio thread only (under lock)
	std::unique_ptr<Slot> owned_;  // owns current_
	std::vector<std::unique_ptr<Slot>> retiredSlots_;
	// What a session keeps of a plugin that couldn't load: saved back unchanged. Main thread, under mainWork_.
	std::shared_ptr<const HostState> missingState_;

	// the Build view, main thread
	PatchState patch_;            // source, name and module: what was compiled last and loaded
	std::string patchError_;
	std::string uploadRefused_;   // why, for the page's next poll
	uint64_t patchRevision_ = 1;  // the DAW loaded a state: the page shows its code
	breadboard::PageWindow *buildWindow_ = nullptr;
	breadboard::Workbench workbench_; // publishing and agents

	// A patch taking over from another: for one block both play, crossfaded, and keys held down play on in the new one.
	NoteTable held_;                            // audio thread
	NoteTable sent_;                            // audio thread: what a MIDI effect started and hasn't ended
	std::array<std::vector<float>, 2> fade_;    // allocated in activate()
	void finishPatchBlock(float *const *out, uint32_t channels, uint32_t frames);
	// the newest output, mono, for the page's live view. Written over without waiting: a picture may hold a few
	// samples that are newer than the rest.
	static constexpr uint32_t kScope = 2048;
	std::array<std::atomic<float>, 2 * kScope> scope_{};
	std::atomic<uint32_t> scopeAt_{0}; // samples written so far
	std::array<std::atomic<float>, 2> peak_{};
	std::atomic<bool> showSound_{false};
	std::atomic<bool> songPlays_{false};
	std::atomic<double> songTempo_{0}; // 0: the DAW didn't say

	// macros
	std::atomic<MacroMap *> macros_{nullptr};
	std::unique_ptr<MacroMap> ownedMacros_;
	std::vector<std::pair<uint64_t, std::unique_ptr<MacroMap>>> retiredMacros_;
	mutable std::mutex macrosInUse_; // held to read macros_ on any other thread than the audio thread, and to free old ones
	// The DAW's values from a flush that couldn't be applied; the next block or flush does. missed_: there are some.
	static constexpr double kNotMissed = -1; // values are normalized
	std::array<std::atomic<double>, kNumMacros> missedMacros_{};
	std::atomic<bool> missed_{false};
	std::vector<std::pair<uint64_t, std::unique_ptr<ParamTable>>> retiredTables_;
	std::vector<std::pair<uint64_t, std::unique_ptr<StateValues>>> retiredValues_;

	// ---- parameters (docs/MESSAGING.md: the table is the single source of truth) ----
public:
	ParamTable *paramTable() const { return current_ ? current_->params.load(std::memory_order_acquire) : nullptr; } // main thread
	std::string paramTextCached(clap_id id, double value); // main thread: value_to_text, cached per (id, value)
	void reconcileParams(size_t count); // main thread: the safety net, re-reads `count` values round-robin
	// The parameters the page shows (its virtualized Params view): texts are formatted only for these and for macro
	// targets. Newly visible ones get a fresh text on the next update.
	void setVisibleParams(std::vector<clap_id> ids); // main thread

private:
	void buildParamTable(Slot &slot);                        // main thread: (re)build from the plugin, then publish
	void refreshParamValues(ParamTable &table, InnerPlugin &inner); // main thread: get_value for every parameter
	struct TextKey {
		clap_id id;
		uint64_t bits;
		bool operator==(const TextKey &o) const { return id == o.id && bits == o.bits; }
	};
	struct TextKeyHash {
		size_t operator()(const TextKey &k) const { return std::hash<uint64_t>()(k.bits * 0x9E3779B97F4A7C15ull ^ k.id); }
	};
	std::unordered_map<TextKey, std::string, TextKeyHash> textCache_;
	size_t reconcileNext_ = 0;
	std::vector<clap_id> visibleParams_;  // sorted
	std::vector<clap_id> pendingTexts_;   // visible parameters still owed a text (formatting is time-budgeted)
	bool wantsText(clap_id id) const;
	choc::value::Value paramValues(ParamTable &table, bool full); // main thread: the params store's values
	choc::value::Value paramsFull();                              // main thread: the params store, whole
	uint64_t paramsGeneration_ = 0;                               // the table the page has the shape of
	uint64_t cacheVersion_ = 1;                                   // packages deleted, compile cache cleared
	void queueText(clap_id id);
	std::array<std::atomic<double>, kNumMacros> macroValues_{};
	std::atomic<uint64_t> processEpoch_{0};
	// Hosts without a transport (clap-wrapper's standalone passes none): our own 120 bpm 4/4 transport, started
	// and stopped from the host UI, so sequencer-driven instruments can play. Starts stopped, so grooveboxes don't
	// run on their own. fallbackTransport_ / fallbackSamples_ are audio-thread only.
	clap_event_transport fallbackTransport_{};
	int64_t fallbackSamples_ = 0;
	std::atomic<bool> fallbackPlaying_{false}, fallbackRewind_{false}, hostHasTransport_{true};
	const clap_event_transport *transportFor(const clap_process *p);

	// UI -> audio events
	choc::fifo::SingleReaderSingleWriterFIFO<UiEvent> uiEvents_;
	choc::fifo::SingleReaderSingleWriterFIFO<UiEvent> uiNotes_; // own queue: parameter flushes never drain notes
	std::mutex uiPushMutex_; // UI pushes come from the main thread only, but keep pushes serialised
	std::bitset<128> uiHeldNotes_; // main thread: notes the UI has started and not yet released
	// DAW notes for the on-screen keyboard (PLAN 5.4): pushed by translateEvents while showDawNotes_, drained by the
	// editor. key -1: all notes off (a wildcard note-off, or the keyboard's queue overflowed).
public:
	struct DawNote {
		int16_t key;
		bool on;
	};

private:
	choc::fifo::SingleReaderSingleWriterFIFO<DawNote> dawNotes_;
	std::atomic<bool> showDawNotes_{false}, dawNotesOverflow_{false};
	// A drag's end is acknowledged once the audio side has applied it (docs/PLAN.md 2.4): uiEvents_ is FIFO, so an
	// end pushed as event n is applied when uiEventsApplied_ reaches n. The params store reports it as `ended`.
	std::atomic<uint64_t> uiEventsApplied_{0}; // [audio-thread] writes
	std::atomic<uint32_t> stateCount_{0};       // states applied; main thread writes
	uint64_t uiEventsPushed_ = 0;               // main thread, under uiPushMutex_
	struct PendingEnd {
		bool macro;
		uint32_t id;
		uint64_t seq;
	};
	std::deque<PendingEnd> pendingEnds_; // main thread
	choc::value::Value takeEnded();       // main thread: the ends applied since the last call

	struct ErrorEntry {
		double time; // ms since the epoch
		std::string source, message;
	};
	std::mutex errorsMutex_;
	std::deque<ErrorEntry> errors_;
	std::atomic<uint64_t> errorsVersion_{1};
	uint64_t bridgeCursor_ = bridgelog::end(); // main thread: what this instance has read of the bridge's log
	std::string lastModuleError_;              // main thread: reported once

	// instance-scope settings (src/api/SettingsSchema.h), main thread; saved in our state
	choc::value::Value instance_ = settings::defaults(Scope::Instance);
	uint64_t instanceVersion_ = 1;

public:
	const choc::value::Value &instance() const { return instance_; }
	uint64_t instanceVersion() const { return instanceVersion_; }
	void setInstance(const choc::value::ValueView &stored);         // from a state: sanitized
	std::string changeInstance(const choc::value::ValueView &change); // from the page: validated; "" or the error
	// Recent errors (PLAN 5.2): load failures ("load"), the module's own error, e.g. a trap ("plugin"), the bridge's
	// diagnostics ("bridge": process-wide, any instance's). Any thread but the audio thread.
	void reportError(const std::string &source, const std::string &message);
	choc::value::Value errorsValue();
	uint64_t errorsVersion() const { return errorsVersion_.load(); }
	void clearErrors();
	std::string moduleError() const; // main thread: the loaded module's error, "" while it runs
	// main thread: the editor shows DAW notes on its keyboard (while open), and drains them each tick
	void showDawNotes(bool on);
	void noteForKeyboard(const clap_event_header *h); // [audio-thread]
	template <typename F> void takeDawNotes(F &&f) {
		DawNote n;
		if (dawNotesOverflow_.exchange(false)) { // a note was dropped (maybe an off): clear the keyboard, not relight it
			while (dawNotes_.pop(n)) {
			}
			f(DawNote{-1, false});
			return;
		}
		while (dawNotes_.pop(n)) f(n);
	}

private:

	// installed packages for the plugin store: a disk scan, so cached (main thread)
	std::vector<CatalogPlugin> installedCache_;
	std::chrono::steady_clock::time_point installedAt_{};
	const std::vector<CatalogPlugin> &installedPlugins();

	// per-block event storage (audio thread)
	EventBuffer innerIn_, takeoverIn_, missedIn_; // takeoverIn_: the held keys, then innerIn_; missedIn_: notes that came during a swap
	const clap_output_events *outerOut_ = nullptr; // valid during process
	clap_output_events innerOut_;
	static bool innerOutTryPush(const clap_output_events *list, const clap_event_header *event);
	struct EventSink;
	Gestures gestures_; // who owns which parameter; only the thread that processes touches it

	// loading
	std::unique_ptr<Load> load_;                      // main thread: the one that is wanted
	std::vector<std::unique_ptr<Load>> droppedLoads_; // main thread: until their threads have ended
	std::mutex loaderStatusMutex_;                    // Load::dropped against the status a loader reports
	std::mutex handedMutex_;
	std::shared_ptr<HandedState> handedState_;        // under handedMutex_: the newest state, from another thread
	std::atomic<bool> finishing_{false};  // inside finishLoad(), whose calls to the DAW may come back to us
	HeldCall restart_;                    // clap_host.request_restart, held back meanwhile
	bool askRestart_ = false;             // under mainWork_: clap_host.request_restart, when that is free
	mutable WorkMutex mainWork_{*this};   // the main thread's work, or a DawCall
	mutable std::atomic<bool> noText_{false}; // a parameter's text was waited for in vain: the others don't wait as well
	std::atomic<bool> offline_{false};    // clap.render: the DAW isn't playing in real time
	bool loadOnInvite_ = false;           // under mainWork_: missingState_ only waits for a valid invite, or a lockout's end
	std::atomic<bool> changed_{false};    // by the user, since the plugin or its state was loaded
	std::atomic<bool> touched_{false};    // since then the user clicked or typed in the plugin's own window
	std::atomic<std::thread::id> holdsRender_{}; // offline: process() waits, as this thread is finishing a load
	std::atomic<int> status_{(int)Status::Empty};
	std::atomic<double> downloadProgress_{0};
	std::mutex statusMutex_;
	std::string statusMessage_;
	std::atomic<uint64_t> stateVersion_{1}; // bumps when the plugin store (and others stamped with it) may have changed

	std::unique_ptr<Editor> editor_;
	std::atomic<std::thread::id> editorThread_{std::this_thread::get_id()}; // created the last one
	friend class Editor;
	friend struct PluginGlue;
};

} // namespace plugincircuit
