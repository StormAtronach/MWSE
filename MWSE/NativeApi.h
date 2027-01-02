#pragma once

#include "MWSENativeApi.h"
#include "NIDefines.h"

namespace NI {
	struct DX8SourceTextureData;
}

namespace mwse::native {
	// The calls of an engine function at its call sites. MWSE redirects all of them or none.
	class CallSites {
	public:
		CallSites(std::initializer_list<DWORD> sites, DWORD engineFunction);

		// True when each site still calls the engine function.
		bool areUnchanged() const;
		// Redirects each site to `to`. Call only after areUnchanged.
		void redirect(DWORD to) const;
		// The first site that does not call the engine function, or 0.
		DWORD findChangedSite() const;

		DWORD getEngineFunction() const;

	private:
		std::vector<DWORD> m_sites;
		DWORD m_engineFunction;
	};

	// Sends the 15 engine call sites of the player's change of cell to the members of TES3::DataHandler, at
	// MWSE's start. The members skip a change off the main thread and fire the native event.
	void installPlayerCellRedirect();

	// An engine point with native listeners. The list of listeners is replaced as a whole at a
	// change, so a fire on any thread takes no lock.
	class EventPoint {
	public:
		using Installer = MwseNativeStatus(*)();

		EventPoint(uint32_t id, const char* name, Installer installer);

		MwseNativeStatus subscribe(const char* module, MwseNativeListener listener, void* user, int32_t priority, MwseNativeHandle handle);
		bool unsubscribe(MwseNativeHandle handle);
		void fire(const void* packet) const;

		uint32_t getID() const;
		const char* getName() const;

	private:
		struct Listener {
			MwseNativeListener function;
			void* user;
			int32_t priority;
			MwseNativeHandle handle;
			std::string module;
		};
		using ListenerList = std::vector<Listener>;

		void publish(std::unique_ptr<ListenerList> list);

		uint32_t m_id;
		const char* m_name;
		Installer m_installer;
		bool m_installed = false;
		std::atomic<const ListenerList*> m_listeners = nullptr;
		// The lists that a fire on another thread can still read. They are kept until exit.
		std::vector<std::unique_ptr<ListenerList>> m_lists;
	};

	// An engine function that one module can replace. MWSE redirects its call sites to
	// `dispatcher`, which calls the owner's function or the engine function.
	class OverrideSlot {
	public:
		using Installer = MwseNativeStatus(*)();

		OverrideSlot(uint32_t id, const char* name, const CallSites* sites, DWORD dispatcher);
		// A slot whose engine places are not one group of calls of the engine function: the
		// installer writes them, and `engineFunction` is what the owner gets.
		OverrideSlot(uint32_t id, const char* name, void* engineFunction, Installer installer);

		MwseNativeStatus claim(const char* module, void* function, void** engineFunction, MwseNativeHandle handle);
		bool release(MwseNativeHandle handle);

		// The owner's function, or the engine function when no module owns the slot.
		template <typename T>
		T getFunction() const {
			const auto owner = m_owner.load(std::memory_order_acquire);
			return reinterpret_cast<T>(owner ? owner : m_engineFunction);
		}

		uint32_t getID() const;

	private:
		uint32_t m_id;
		const char* m_name;
		const CallSites* m_sites = nullptr;
		DWORD m_dispatcher = 0;
		Installer m_installer = nullptr;
		void* m_engineFunction;
		bool m_installed = false;
		std::atomic<void*> m_owner = nullptr;
		MwseNativeHandle m_handle = 0;
		std::string m_module;
	};

	// The scale of the UI that a module requested.
	class UIScale {
	public:
		MwseNativeStatus request(const char* module, float scale);
		void query(MwseNativeUIScaleV1* packet) const;

		bool isRequested() const;
		float getScale() const;

	private:
		MwseNativeStatus installPickRay();

		float m_scale = 1.0f;
		bool m_requested = false;
		bool m_pickRayInViewSize = false;
		bool m_configureInstalled = false;
	};

	// The targets of the redirected call sites of the overrides. Each calls the owner's function
	// or the engine function. The engine's thiscall functions take __fastcall with an unused
	// second parameter.
	class Dispatch {
	public:
		static void __fastcall cameraRootCullShow(void* root, DWORD unused, void* camera);
		static void __fastcall readMapTile(void* renderTarget, DWORD unused, bool skip);
		static void __fastcall purgeTextures(void* dataHandler, DWORD unused);
		static void __fastcall paintMapCell(void* recordsHandler, DWORD unused, void* cell);
		static void* __cdecl takeSavePicture(const char* fileName);
		static D3DLOCKED_RECT* __fastcall lockRenderTarget(void* renderTarget, DWORD unused, void* texture);
		static void __fastcall unlockRenderTarget(void* renderTarget, DWORD unused, D3DLOCKED_RECT* lockedRect, int copyBack);
		static void __fastcall renderFogOfWar(void* renderTarget, DWORD unused, void* texture, void* bitmap, bool smallBlobs);
		static void __fastcall drawFogBlob(void* renderTarget, DWORD unused, void* texture, int x, int y, int size);

		// The light attach radius: the two engine functions with the radius of the owner, then
		// the event of the light placed.
		static void __cdecl updateDynamicLightingForPointLight(void* light, void* cell, int radius, int lightFlags, int isTorch);
		static void __cdecl updateLightHelper(void* light, void* reference, int radius, int lightFlags, int highPriority);
		static int32_t __cdecl engineLightAttachRadius(const void* light, int32_t radius);

		// The removal of a light from the world: the event, then the engine function.
		static void __cdecl resetLightDynamicEffect(void* light);

		// The draw of an accumulator's queue: the engine function, then the event.
		static void __fastcall finishAccumulating(void* accumulator, DWORD unused);

		// The player's change of cell at the engine's calls: the engine function, then the
		// event. The calls of the load of a saved game take `changePlayerCellAtGameLoad`.
		static void __cdecl changePlayerCell(NI::Point3 position, NI::Point3 orientation, void* cell, int updateCollision);
		static void __cdecl changePlayerCellAtGameLoad(NI::Point3 position, NI::Point3 orientation, void* cell, int updateCollision);
		static void __cdecl changePlayerCellWithCompanions(NI::Point3 position, NI::Point3 orientation, void* cell);

		// The frame timer: the target of the four uses of the engine's `timeGetTime`.
		static uint32_t __stdcall frameTimer();
		static uint32_t __stdcall engineFrameTimer();

		// The source of a map tile: the engine draws it. The places that ask are a patch of MWSE
		// (PatchUtil.cpp), which is there without an owner too.
		static int32_t __cdecl engineMapTileSource(void* cell, int32_t gridX, int32_t gridY);

		// The destruction of a camera and of a rendered texture: the event, then the engine
		// function.
		static void __fastcall destroyCamera(void* camera, DWORD unused);
		static void __fastcall destroyRenderedTexture(void* texture, DWORD unused);

		static void __fastcall clickLoadingScreen(void* camera, DWORD unused, int32_t dontFinishAccumulating);
		static void __fastcall takeScreenshot(void* renderTarget, DWORD unused);

		// The Direct3D texture of a source texture.
		static int32_t __stdcall createSourceTexture(IDirect3DDevice8* device, NI::DX8SourceTextureData* textureData, void* pixelData, uint32_t format);
		static int32_t __stdcall engineCreateSourceTexture(IDirect3DDevice8* device, NI::DX8SourceTextureData* textureData, void* pixelData, uint32_t format);

		// The two slots of the virtual table of NiDDSReader.
		static void* __fastcall readDDSFile(void* reader, DWORD unused, void* file, void* pixelData);
		static uint8_t __fastcall decodeDDSHeader(void* reader, DWORD unused, void* file, uint32_t* width, uint32_t* height, void* pixelFormat, uint8_t* mipmap);
	};

	// The requests that change a value in the engine's code: the light limit of a node, the
	// ripples, the intro movies. And the game's pixel shader setting, which TES3::Game applies
	// when the game reads its settings.
	class EngineSettings {
	public:
		MwseNativeStatus requestLightLimit(const char* module, uint32_t limit);
		MwseNativeStatus requestRipples(const char* module, bool enabled);
		MwseNativeStatus requestIntroMovies(const char* module, bool play);
		MwseNativeStatus requestSunGlare(const char* module, bool enabled);
		MwseNativeStatus requestPixelShader(const char* module, bool enabled);
	};

	// The request of MGE XE's API (MWSE_NATIVE_REQUEST_MGE_API): MGE XE withdraws the API that
	// it gave to MGEInterface, and MWSE's idle API takes its place.
	class MgeApiLink {
	public:
		MwseNativeStatus request(const char* module, bool inUse);

	private:
		bool m_withdrawn = false;
	};

	// The facts of the game's lights that a module reads: the light records.
	class LightFacts {
	public:
		MwseNativeStatus queryRecords(MwseNativeLightRecordsV1* packet) const;
	};

	class Registry {
	public:
		static Registry& get();

		// The table of the export, or null for a version newer than this MWSE has.
		static const MwseNativeApiV1* getTable(uint32_t version);

		void setMainThread(DWORD threadID);
		bool isMainThread() const;

		EventPoint cameraTransformsUpdated;
		EventPoint uiConfigured;
		EventPoint gameIdsResolved;
		EventPoint accumulatorFinished;
		EventPoint playerCellChanged;
		EventPoint lightPlaced;
		EventPoint lightRemoved;
		EventPoint frameStarted;
		EventPoint cameraDestroyed;
		EventPoint renderedTextureDestroyed;
		OverrideSlot cameraRootCullShow;
		OverrideSlot mapTileRead;
		OverrideSlot texturePurge;
		OverrideSlot mapCellPaint;
		OverrideSlot savePicture;
		OverrideSlot renderTargetLock;
		OverrideSlot renderTargetUnlock;
		OverrideSlot fogRender;
		OverrideSlot fogBlob;
		OverrideSlot lightAttachRadius;
		OverrideSlot frameTimer;
		OverrideSlot mapTileSource;
		OverrideSlot loadingScreenClick;
		OverrideSlot screenshot;
		OverrideSlot sourceTextureCreate;
		OverrideSlot ddsReadFile;
		OverrideSlot ddsDecodeHeader;
		UIScale uiScale;
		EngineSettings engineSettings;
		MgeApiLink mgeApiLink;
		LightFacts lightFacts;

	private:
		Registry();

		static MwseNativeStatus __cdecl subscribe(const char* module, uint32_t eventId, MwseNativeListener listener, void* user, int32_t priority, MwseNativeHandle* handle);
		static void __cdecl unsubscribe(MwseNativeHandle handle);
		static MwseNativeStatus __cdecl claim(const char* module, uint32_t overrideId, void* function, void** engineFunction, MwseNativeHandle* handle);
		static void __cdecl release(MwseNativeHandle handle);
		static MwseNativeStatus __cdecl request(const char* module, uint32_t requestId, const void* packet);
		static MwseNativeStatus __cdecl query(uint32_t queryId, void* packet);

		EventPoint* findEvent(uint32_t id);
		OverrideSlot* findOverride(uint32_t id);
		MwseNativeHandle nextHandle();

		DWORD m_mainThread = 0;
		MwseNativeHandle m_lastHandle = 0;
		std::unordered_map<MwseNativeHandle, EventPoint*> m_eventHandles;
		std::unordered_map<MwseNativeHandle, OverrideSlot*> m_overrideHandles;
	};
}
