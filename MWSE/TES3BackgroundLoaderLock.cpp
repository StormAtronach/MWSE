#include "TES3BackgroundLoaderLock.h"

#include "TES3Cell.h"
#include "TES3CriticalSection.h"
#include "TES3DataHandler.h"
#include "TES3Game.h"
#include "TES3MobManager.h"
#include "TES3WorldController.h"

#include "LuaManager.h"
#include "Log.h"
#include "MemoryUtil.h"

namespace TES3 {
	bool BackgroundLoaderLock::installed = false;
	SRWLOCK BackgroundLoaderLock::lock = SRWLOCK_INIT;
	HANDLE BackgroundLoaderLock::mainHasLock = nullptr;
	volatile LONG BackgroundLoaderLock::mainWants = 0;
	thread_local unsigned int BackgroundLoaderLock::mainDepth = 0;
	thread_local bool BackgroundLoaderLock::loaderHolds = false;
	BackgroundLoaderLock::Counts BackgroundLoaderLock::counts = {};
	BackgroundLoaderLock::Counts BackgroundLoaderLock::written = {};
	DWORD BackgroundLoaderLock::writtenTick = 0;
	LARGE_INTEGER BackgroundLoaderLock::frequency = {};

	static const char* const CHECK_NAMES[BackgroundLoaderLock::CHECK_COUNT] = {
		"UpdateEffects section", "ResumeBackgroundThread section", "audio events section", "sounds section",
		"MobManager props section", "MobManager mobs section", "ProcessManager section", "ProjectileManager section", "Lua state",
		"row load outside the frame",
	};
	static const char* const WAIT_NAMES[3] = { "saveGame", "expireCorpse", "startNewGame" };

	bool BackgroundLoaderLock::callsTo(DWORD address, DWORD target) {
		const auto bytes = reinterpret_cast<const BYTE*>(address);
		return bytes[0] == 0xE8 && address + 5 + *reinterpret_cast<const DWORD*>(address + 1) == target;
	}

	bool BackgroundLoaderLock::sitesHoldGameBytes() {
		// call dword ptr [Sleep]
		const BYTE sleepCall[] = { 0xFF, 0x15, 0xEC, 0x60, 0x74, 0x00 };
		if (!std::equal(std::begin(sleepCall), std::end(sleepCall), reinterpret_cast<const BYTE*>(FRAME_SLEEP))) {
			return false;
		}
		if (!callsTo(LOADER_CALL_FIRST, ADD_REFERENCE) || !callsTo(LOADER_CALL_SECOND, ADD_REFERENCE) || !callsTo(MAIN_LOOP_CALL, MAIN_LOOP)) {
			return false;
		}
		for (const auto site : LOAD_ROW_CALLS) {
			if (!callsTo(site, LOAD_ROW)) {
				return false;
			}
		}
		for (const auto site : WAIT_CALLS) {
			if (!callsTo(site, WAIT_FOR_LOADER)) {
				return false;
			}
		}
		for (auto i = 0u; i < std::size(DESTROY_CALLS); ++i) {
			if (!callsTo(DESTROY_CALLS[i], DESTROY_TARGETS[i])) {
				return false;
			}
		}
		return true;
	}

	void BackgroundLoaderLock::install() {
		if (!sitesHoldGameBytes()) {
			mwse::log::getLog() << "background loader lock: a call site does not hold the game's bytes; no site is changed." << std::endl;
			return;
		}

		mainHasLock = CreateEventA(nullptr, TRUE, TRUE, nullptr);
		if (mainHasLock == nullptr) {
			mwse::log::getLog() << "background loader lock: the event could not be made (error " << GetLastError() << "); no site is changed." << std::endl;
			return;
		}

		se::memory::genCallEnforced(LOADER_CALL_FIRST, ADD_REFERENCE, reinterpret_cast<DWORD>(&addReferenceFirst));
		se::memory::genCallEnforced(LOADER_CALL_SECOND, ADD_REFERENCE, reinterpret_cast<DWORD>(&addReferenceSecond));
		se::memory::genCallEnforced(MAIN_LOOP_CALL, MAIN_LOOP, reinterpret_cast<DWORD>(&mainLoop));
		se::memory::genCallUnprotected(FRAME_SLEEP, reinterpret_cast<DWORD>(&frameSleep), 0x6);
		for (const auto site : LOAD_ROW_CALLS) {
			se::memory::genCallEnforced(site, LOAD_ROW, reinterpret_cast<DWORD>(&loadExteriorCellRow));
		}
		for (const auto site : WAIT_CALLS) {
			se::memory::genCallEnforced(site, WAIT_FOR_LOADER, reinterpret_cast<DWORD>(&waitForBackgroundThread));
		}
		const DWORD destroyWrappers[std::size(DESTROY_CALLS)] = {
			reinterpret_cast<DWORD>(&unloadBufferedExteriorCell),
			reinterpret_cast<DWORD>(&scanClearRespawnCorpses),
			reinterpret_cast<DWORD>(&registerLoadedExteriorCell),
			reinterpret_cast<DWORD>(&registerLoadedExteriorCell),
		};
		for (auto i = 0u; i < std::size(DESTROY_CALLS); ++i) {
			se::memory::genCallEnforced(DESTROY_CALLS[i], DESTROY_TARGETS[i], destroyWrappers[i]);
		}
		QueryPerformanceFrequency(&frequency);
		installed = true;
		writtenTick = GetTickCount();

		mwse::log::getLog() << "background loader lock: on; the loader's calls 0x48ffa7 0x48ffbb, the frame 0x41722d, the frame sleep 0x41be7b,"
			" the row loads 0x486951 0x48698e, the waits for the loader 0x4c446e 0x4ebd4a 0x5fb445,"
			" the loader's destroy calls 0x48feb5 0x48ff18 0x48fff5 0x490028." << std::endl;
	}

	bool BackgroundLoaderLock::isInstalled() {
		return installed;
	}

	void BackgroundLoaderLock::acquireLoader() {
		// A thread that holds the lock for a frame does not take it again.
		if (mainDepth > 0) {
			return;
		}

		const auto dataHandler = DataHandler::get();
		const auto pause = reinterpret_cast<volatile char*>(&dataHandler->unknown_0xB50E);
		const auto parked = reinterpret_cast<volatile char*>(&dataHandler->unknown_0xB50F);
		for (;;) {
			// Parked between two references while it waits, so that a wait of the game thread for the loader returns.
			*parked = 1;
			if (mainWants != 0 && WaitForSingleObject(mainHasLock, LOADER_WAIT_TIMEOUT_MS) == WAIT_TIMEOUT) {
				InterlockedIncrement(&counts.loaderWaitTimeouts);
			}
			AcquireSRWLockExclusive(&lock);
			if (*pause == 0) {
				break;
			}

			// A pause of the game thread is open: give the lock back until the pause ends.
			ReleaseSRWLockExclusive(&lock);
			InterlockedIncrement(&counts.pausesMet);
			while (*pause != 0) {
				Sleep(0);
			}
		}
		*parked = 0;
		loaderHolds = true;
	}

	// The acquire of a destroy span: no park and no pause check (see the header). A wait of the game thread for the
	// loader gives the lock up in its poll sleep, so this acquire ends.
	void BackgroundLoaderLock::acquireLoaderPlain() {
		if (mainWants != 0 && WaitForSingleObject(mainHasLock, LOADER_WAIT_TIMEOUT_MS) == WAIT_TIMEOUT) {
			InterlockedIncrement(&counts.loaderWaitTimeouts);
		}
		AcquireSRWLockExclusive(&lock);
		loaderHolds = true;
	}

	BackgroundLoaderLock::DestroySpan::DestroySpan(DWORD returnAddress) : site(-1), took(false), start(0) {
		const auto callSite = returnAddress - 5;
		for (auto i = 0u; i < std::size(DESTROY_CALLS); ++i) {
			if (DESTROY_CALLS[i] == callSite) {
				site = int(i);
			}
		}

		// A thread that already holds the lock (the frame, or a loader span) does not take it again.
		if (mainDepth > 0 || loaderHolds) {
			return;
		}
		acquireLoaderPlain();
		took = true;
		start = timestamp();
	}

	BackgroundLoaderLock::DestroySpan::~DestroySpan() {
		if (!took) {
			return;
		}
		if (site >= 0) {
			InterlockedIncrement(&counts.destroySpans[site]);
			raiseTo(counts.destroyLongestMicroseconds[site], microsecondsSince(start));
		}
		releaseLoader();
	}

	void BackgroundLoaderLock::releaseLoader() {
		if (!loaderHolds) {
			return;
		}
		loaderHolds = false;
		ReleaseSRWLockExclusive(&lock);
	}

	// The game thread waits in the kernel. While it waits, the loader runs at no less than normal priority, and its
	// own priority is put back after the wait.
	void BackgroundLoaderLock::acquireMain() {
		checkOrder();
		if (TryAcquireSRWLockExclusive(&lock)) {
			return;
		}

		const auto start = timestamp();
		ResetEvent(mainHasLock);
		InterlockedExchange(&mainWants, 1);

		const auto dataHandler = DataHandler::get();
		const auto loader = dataHandler ? dataHandler->backgroundThread : nullptr;
		const auto saved = loader ? GetThreadPriority(loader) : THREAD_PRIORITY_ERROR_RETURN;
		const auto raised = saved != THREAD_PRIORITY_ERROR_RETURN && saved < THREAD_PRIORITY_NORMAL
			&& SetThreadPriority(loader, THREAD_PRIORITY_NORMAL);

		AcquireSRWLockExclusive(&lock);

		if (raised) {
			SetThreadPriority(loader, saved);
		}
		InterlockedExchange(&mainWants, 0);
		SetEvent(mainHasLock);
		recordMainWait(microsecondsSince(start));
	}

	LONGLONG BackgroundLoaderLock::timestamp() {
		LARGE_INTEGER counter;
		QueryPerformanceCounter(&counter);
		return counter.QuadPart;
	}

	// Saturates at the largest LONG.
	LONG BackgroundLoaderLock::microsecondsSince(LONGLONG start) {
		const auto elapsed = (timestamp() - start) * 1000000 / frequency.QuadPart;
		return LONG(std::min<LONGLONG>(elapsed, LONG_MAX));
	}

	// Only one thread writes each longest value, so a read and an exchange are enough.
	void BackgroundLoaderLock::raiseTo(LONG& longest, LONG value) {
		if (value > *reinterpret_cast<volatile LONG*>(&longest)) {
			InterlockedExchange(&longest, value);
		}
	}

	void BackgroundLoaderLock::recordMainWait(LONG microseconds) {
		InterlockedIncrement(&counts.mainWaits);
		if (microseconds > LONG_WAIT_MICROSECONDS) {
			InterlockedIncrement(&counts.mainLongWaits);
		}
		InterlockedExchangeAdd(&counts.mainWaitMicroseconds, std::min<LONG>(microseconds, LONG_MAX - counts.mainWaitMicroseconds));
		raiseTo(counts.mainLongestWaitMicroseconds, microseconds);
	}

	void BackgroundLoaderLock::releaseMain() {
		ReleaseSRWLockExclusive(&lock);
	}

	// At each acquire of the game thread, this thread holds none of the locks that come after this lock in the order.
	// The archive sections are one for each archive object and are not checked.
	void BackgroundLoaderLock::checkOrder() {
		const auto self = GetCurrentThreadId();
		const auto owned = [self](const CriticalSection* section) {
			return section != nullptr && DWORD(reinterpret_cast<uintptr_t>(section->OwningThread)) == self;
		};
		if (owned(reinterpret_cast<const CriticalSection*>(UPDATE_EFFECTS_SECTION))) {
			fail(UPDATE_EFFECTS);
		}
		const auto dataHandler = DataHandler::get();
		if (dataHandler != nullptr) {
			if (owned(dataHandler->criticalSection)) {
				fail(RESUME_BACKGROUND);
			}
			if (owned(dataHandler->criticalSectionAudioEvents)) {
				fail(AUDIO_LISTS);
			}
			if (dataHandler->nonDynamicData != nullptr && owned(&dataHandler->nonDynamicData->criticalSectionSounds)) {
				fail(RECORDS_SOUNDS);
			}
		}
		// The sections that the loader's destroy calls reach, and the reference span too.
		const auto worldController = WorldController::get();
		const auto mobManager = worldController ? worldController->mobManager : nullptr;
		if (mobManager != nullptr) {
			if (owned(&mobManager->criticalSection_Props)) {
				fail(MOB_PROPS);
			}
			if (owned(&mobManager->criticalSection_Mobs)) {
				fail(MOB_MOBS);
			}
			if (mobManager->processManager != nullptr && owned(&mobManager->processManager->criticalSection)) {
				fail(PROCESS_MANAGER);
			}
			if (mobManager->projectileManager != nullptr && owned(&mobManager->projectileManager->criticalSection)) {
				fail(PROJECTILE_MANAGER);
			}
		}
		if (mwse::lua::LuaManager::currentThreadHoldsState()) {
			fail(LUA_STATE);
		}
	}

	void BackgroundLoaderLock::fail(Check check) {
		InterlockedIncrement(&counts.checkFailures[check]);
	}

	void BackgroundLoaderLock::sleep(DWORD milliseconds) {
		if (!installed || mainDepth == 0) {
			Sleep(milliseconds);
			return;
		}

		InterlockedIncrement(&counts.drainYields);
		releaseMain();
		Sleep(milliseconds);
		acquireMain();
	}

	BackgroundLoaderLock::Counts BackgroundLoaderLock::snapshot() {
		const auto read = [](const LONG& value) {
			return *reinterpret_cast<const volatile LONG*>(&value);
		};

		Counts now = {};
		now.frameYields = read(counts.frameYields);
		now.drainYields = read(counts.drainYields);
		for (auto i = 0u; i < std::size(now.waits); ++i) {
			now.waits[i] = read(counts.waits[i]);
		}
		now.pausesMet = read(counts.pausesMet);
		now.rowLoads = read(counts.rowLoads);
		now.loaderWaitTimeouts = read(counts.loaderWaitTimeouts);
		for (auto i = 0u; i < CHECK_COUNT; ++i) {
			now.checkFailures[i] = read(counts.checkFailures[i]);
		}
		now.mainWaits = read(counts.mainWaits);
		now.mainLongWaits = read(counts.mainLongWaits);
		now.mainWaitMicroseconds = read(counts.mainWaitMicroseconds);
		now.mainLongestWaitMicroseconds = read(counts.mainLongestWaitMicroseconds);
		for (auto i = 0u; i < std::size(now.destroySpans); ++i) {
			now.destroySpans[i] = read(counts.destroySpans[i]);
			now.destroyLongestMicroseconds[i] = read(counts.destroyLongestMicroseconds[i]);
		}
		return now;
	}

	// The frame yields come with every frame: a change of them alone writes no line. Every other count is pending when
	// it changed, so that the line has the last values within one interval after the last change.
	bool BackgroundLoaderLock::countsDiffer(const Counts& now, const Counts& before) {
		if (now.drainYields != before.drainYields || now.pausesMet != before.pausesMet || now.loaderWaitTimeouts != before.loaderWaitTimeouts) {
			return true;
		}
		if (now.rowLoads != before.rowLoads || now.mainWaits != before.mainWaits) {
			return true;
		}
		for (auto i = 0u; i < std::size(now.destroySpans); ++i) {
			if (now.destroySpans[i] != before.destroySpans[i]) {
				return true;
			}
		}
		for (auto i = 0u; i < std::size(now.waits); ++i) {
			if (now.waits[i] != before.waits[i]) {
				return true;
			}
		}
		for (auto i = 0u; i < CHECK_COUNT; ++i) {
			if (now.checkFailures[i] != before.checkFailures[i]) {
				return true;
			}
		}
		return false;
	}

	// The first loader wait timeout and the first failure of each check.
	bool BackgroundLoaderLock::firstFault(const Counts& now, const Counts& before) {
		if (before.loaderWaitTimeouts == 0 && now.loaderWaitTimeouts > 0) {
			return true;
		}
		for (auto i = 0u; i < CHECK_COUNT; ++i) {
			if (before.checkFailures[i] == 0 && now.checkFailures[i] > 0) {
				return true;
			}
		}
		return false;
	}

	// One line when a count changed: at most one each EVENT_LINE_INTERVAL_MS, and a change inside that interval is
	// written at the first frame after it. A first fault is written at once.
	void BackgroundLoaderLock::reportEvents() {
		const auto now = snapshot();
		if (!countsDiffer(now, written)) {
			return;
		}

		const auto tick = GetTickCount();
		if (!firstFault(now, written) && tick - writtenTick < EVENT_LINE_INTERVAL_MS) {
			return;
		}

		writeEventLine(now);
		written = now;
		writtenTick = tick;
	}

	void BackgroundLoaderLock::writeEventLine(const Counts& line) {
		auto& log = mwse::log::getLog();
		log << "background loader lock: drain yields " << line.drainYields << "; waits that found the loader running:";
		for (auto i = 0u; i < std::size(line.waits); ++i) {
			log << " " << WAIT_NAMES[i] << " " << line.waits[i];
		}
		log << "; pauses met by the loader " << line.pausesMet << "; loader wait timeouts " << line.loaderWaitTimeouts
			<< "; frame yields " << line.frameYields << "; row loads " << line.rowLoads << "; check failures:";
		for (auto i = 0u; i < CHECK_COUNT; ++i) {
			log << " " << CHECK_NAMES[i] << " " << line.checkFailures[i] << (i + 1 < CHECK_COUNT ? "," : ";");
		}
		log << " game thread waits " << line.mainWaits << " (over " << LONG_WAIT_MICROSECONDS << " us " << line.mainLongWaits
			<< "), total " << line.mainWaitMicroseconds << " us, longest " << line.mainLongestWaitMicroseconds << " us; destroy spans:";
		for (auto i = 0u; i < std::size(DESTROY_CALLS); ++i) {
			log << " 0x" << std::hex << DESTROY_CALLS[i] << std::dec << " " << line.destroySpans[i] << " (longest "
				<< line.destroyLongestMicroseconds[i] << " us)" << (i + 1 < std::size(DESTROY_CALLS) ? "," : ".");
		}
		log << std::endl;
	}

	void __fastcall BackgroundLoaderLock::addReferenceFirst(DataHandler* dataHandler, DWORD, Reference* reference, NI::Node* staticsRoot, NI::Node* pickableRoot, int mode) {
		acquireLoader();
		dataHandler->addReferenceToSceneGraphAddScriptInstance(reference, staticsRoot, pickableRoot, mode);
	}

	void __fastcall BackgroundLoaderLock::addReferenceSecond(DataHandler* dataHandler, DWORD, Reference* reference, NI::Node* staticsRoot, NI::Node* pickableRoot, int mode) {
		dataHandler->addReferenceToSceneGraphAddScriptInstance(reference, staticsRoot, pickableRoot, mode);
		releaseLoader();
	}

	void __fastcall BackgroundLoaderLock::mainLoop(Game* game) {
		if (mainDepth++ == 0) {
			acquireMain();
		}

		game->mainLoop();

		if (--mainDepth == 0) {
			releaseMain();
			reportEvents();
		}
	}

	void __stdcall BackgroundLoaderLock::frameSleep(DWORD milliseconds) {
		if (mainDepth == 0) {
			Sleep(milliseconds);
			return;
		}

		InterlockedIncrement(&counts.frameYields);
		releaseMain();
		Sleep(milliseconds);
		acquireMain();
	}

	void __fastcall BackgroundLoaderLock::loadExteriorCellRow(DataHandler* dataHandler, DWORD, int direction, int coordinate) {
		InterlockedIncrement(&counts.rowLoads);
		if (mainDepth == 0) {
			fail(ROW_LOAD_OUTSIDE_FRAME);
		}
		dataHandler->loadExteriorCellRow(direction, coordinate);
	}

	void __fastcall BackgroundLoaderLock::waitForBackgroundThread(DataHandler* dataHandler) {
		// Only a wait that finds the loader running is counted.
		if (dataHandler->backgroundThreadRunning) {
			const auto site = reinterpret_cast<DWORD>(_ReturnAddress()) - 5;
			for (auto i = 0u; i < std::size(WAIT_CALLS); ++i) {
				if (WAIT_CALLS[i] == site) {
					InterlockedIncrement(&counts.waits[i]);
				}
			}
		}
		dataHandler->waitForBackgroundThread();
	}

	bool __fastcall BackgroundLoaderLock::unloadBufferedExteriorCell(DataHandler* dataHandler, DWORD, bool onlyWhenFull) {
		const DestroySpan span(reinterpret_cast<DWORD>(_ReturnAddress()));
		return dataHandler->unloadBufferedExteriorCell(onlyWhenFull);
	}

	int __fastcall BackgroundLoaderLock::scanClearRespawnCorpses(Cell* cell) {
		const DestroySpan span(reinterpret_cast<DWORD>(_ReturnAddress()));
		return cell->scanClearRespawnCorpses();
	}

	void __fastcall BackgroundLoaderLock::registerLoadedExteriorCell(DataHandler* dataHandler, DWORD, Cell* cell) {
		const DestroySpan span(reinterpret_cast<DWORD>(_ReturnAddress()));
		dataHandler->registerLoadedExteriorCell(cell);
	}
}
