#pragma once

#include "NIDefines.h"
#include "TES3Defines.h"

namespace TES3 {
	// One lock between the background cell loader and the game thread's frame.
	// - The loader holds it while it adds one reference to the scene: across its two calls of
	//   DataHandler::addReferenceToSceneGraphAddScriptInstance (0x48FFA7, 0x48FFBB).
	// - The loader holds it for each of its calls that destroy scene nodes (DESTROY_CALLS). These spans neither park the
	//   loader nor wait for a pause of the game thread: the engine's loader reads the pause only between references.
	// - The game thread holds it for each call of Game::mainLoop (0x41722D). It gives the lock up only in the sleep
	//   after the frame (0x41BE7B) and in the poll sleep of the wait for the loader (LuaManager::sleepYieldingStateLock).
	// The order of the locks: this lock comes before the Lua state and before the engine's critical sections.
	// MWSE installs it when LockBackgroundLoader is on. When it is off, no site is changed and nothing takes the lock.
	struct BackgroundLoaderLock {
		static constexpr DWORD LOADER_CALL_FIRST = 0x48FFA7;
		static constexpr DWORD LOADER_CALL_SECOND = 0x48FFBB;
		static constexpr DWORD ADD_REFERENCE = 0x486330;
		static constexpr DWORD MAIN_LOOP_CALL = 0x41722D;
		static constexpr DWORD MAIN_LOOP = 0x41AAF0;
		static constexpr DWORD FRAME_SLEEP = 0x41BE7B;
		static constexpr DWORD LOAD_ROW_CALLS[2] = { 0x486951, 0x48698E };
		static constexpr DWORD LOAD_ROW = 0x4873D0;
		static constexpr DWORD WAIT_CALLS[3] = { 0x4C446E, 0x4EBD4A, 0x5FB445 };
		static constexpr DWORD WAIT_FOR_LOADER = 0x48EB10;
		static constexpr DWORD UPDATE_EFFECTS_SECTION = 0x7DE798;
		static constexpr DWORD LOADER_WAIT_TIMEOUT_MS = 1000;
		static constexpr DWORD EVENT_LINE_INTERVAL_MS = 10000;
		// The loader's calls that destroy scene nodes, outside its reference span: the unload of a buffered cell, the
		// corpse scan, and the registration of a loaded cell (two calls, one on each branch).
		static constexpr DWORD DESTROY_CALLS[4] = { 0x48FEB5, 0x48FF18, 0x48FFF5, 0x490028 };
		// The target of each of DESTROY_CALLS.
		static constexpr DWORD UNLOAD_BUFFERED_CELL = 0x48FA00;
		static constexpr DWORD SCAN_CLEAR_CORPSES = 0x4E29B0;
		static constexpr DWORD REGISTER_LOADED_CELL = 0x489EC0;
		static constexpr DWORD DESTROY_TARGETS[4] = { UNLOAD_BUFFERED_CELL, SCAN_CLEAR_CORPSES, REGISTER_LOADED_CELL, REGISTER_LOADED_CELL };
		// A wait of the game thread longer than one frame at 60 Hz.
		static constexpr LONG LONG_WAIT_MICROSECONDS = 16700;

		// The order checks at each acquire of the game thread, and the check that the row load runs inside the frame.
		enum Check {
			UPDATE_EFFECTS, RESUME_BACKGROUND, AUDIO_LISTS, RECORDS_SOUNDS, MOB_PROPS, MOB_MOBS, PROCESS_MANAGER, PROJECTILE_MANAGER,
			LUA_STATE, ROW_LOAD_OUTSIDE_FRAME, CHECK_COUNT
		};

		// The counters of the event line. Each is written with an interlocked operation. The game thread alone writes
		// the main wait counters, and the loader alone writes the destroy span counters.
		struct Counts {
			LONG frameYields;
			LONG drainYields;
			LONG waits[3];
			LONG pausesMet;
			LONG rowLoads;
			LONG loaderWaitTimeouts;
			LONG checkFailures[CHECK_COUNT];
			// The acquires of the game thread that did not get the lock at once, those longer than
			// LONG_WAIT_MICROSECONDS, and their total and longest wait.
			LONG mainWaits;
			LONG mainLongWaits;
			LONG mainWaitMicroseconds;
			LONG mainLongestWaitMicroseconds;
			// For each of DESTROY_CALLS: the spans that the loader held the lock for, and the longest of them.
			LONG destroySpans[4];
			LONG destroyLongestMicroseconds[4];
		};

		// Checks every site, then changes them all, and writes one log line. When a site does not hold the game's bytes,
		// no site is changed. Call it before Game::initialize, while the loader thread does not exist yet.
		static void install();
		static bool isInstalled();

		// The poll sleep of the wait for the loader. In a frame of the game thread it gives the lock up for the sleep.
		// When the lock is not installed it only sleeps.
		static void sleep(DWORD milliseconds);

		static void __fastcall addReferenceFirst(DataHandler* dataHandler, DWORD, Reference* reference, NI::Node* staticsRoot, NI::Node* pickableRoot, int mode);
		static void __fastcall addReferenceSecond(DataHandler* dataHandler, DWORD, Reference* reference, NI::Node* staticsRoot, NI::Node* pickableRoot, int mode);
		static void __fastcall mainLoop(Game* game);
		static void __stdcall frameSleep(DWORD milliseconds);
		static void __fastcall loadExteriorCellRow(DataHandler* dataHandler, DWORD, int direction, int coordinate);
		static void __fastcall waitForBackgroundThread(DataHandler* dataHandler);
		static bool __fastcall unloadBufferedExteriorCell(DataHandler* dataHandler, DWORD, bool onlyWhenFull);
		static int __fastcall scanClearRespawnCorpses(Cell* cell);
		static void __fastcall registerLoadedExteriorCell(DataHandler* dataHandler, DWORD, Cell* cell);

	private:
		// The loader holds the lock for one call of DESTROY_CALLS while this lives, and its span is counted for the
		// call site that the return address names.
		class DestroySpan {
		public:
			explicit DestroySpan(DWORD returnAddress);
			~DestroySpan();
			DestroySpan(const DestroySpan&) = delete;
			DestroySpan& operator=(const DestroySpan&) = delete;

		private:
			int site;
			bool took;
			LONGLONG start;
		};

		static void acquireLoaderPlain();
		static bool callsTo(DWORD address, DWORD target);
		static bool sitesHoldGameBytes();
		static void acquireLoader();
		static void releaseLoader();
		static void acquireMain();
		static void releaseMain();
		static void checkOrder();
		static void fail(Check check);
		static LONGLONG timestamp();
		static LONG microsecondsSince(LONGLONG start);
		static void raiseTo(LONG& longest, LONG value);
		static void recordMainWait(LONG microseconds);
		static Counts snapshot();
		static bool countsDiffer(const Counts& now, const Counts& before);
		static bool firstFault(const Counts& now, const Counts& before);
		// The game thread, after each frame: writes the event line when a counter other than the frame yields changed.
		static void reportEvents();
		static void writeEventLine(const Counts& line);

		static bool installed;
		static SRWLOCK lock;
		static HANDLE mainHasLock;
		static volatile LONG mainWants;
		static thread_local unsigned int mainDepth;
		static thread_local bool loaderHolds;
		static Counts counts;
		static Counts written;
		static DWORD writtenTick;
		static LARGE_INTEGER frequency;
	};
}
