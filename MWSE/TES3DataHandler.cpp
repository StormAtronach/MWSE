#include "TES3DataHandler.h"

#include "Log.h"
#include "LuaManager.h"
#include "LuaUtil.h"
#include "MemoryUtil.h"

#include "LuaAddSoundEvent.h"
#include "LuaAddTempSoundEvent.h"
#include "LuaKeyframesLoadEvent.h"
#include "LuaKeyframesLoadedEvent.h"
#include "LuaLoadedGameEvent.h"
#include "LuaLoadGameEvent.h"
#include "LuaMeshLoadedEvent.h"
#include "LuaMeshLoadEvent.h"
#include "LuaSavedGameEvent.h"
#include "LuaSaveGameEvent.h"
#include "NativeApi.h"

#include "StringUtil.h"
#include "TES3Util.h"

#include "TES3Actor.h"
#include "TES3Alchemy.h"
#include "TES3AnimationGroup.h"
#include "TES3Cell.h"
#include "TES3DialogueInfo.h"
#include "TES3GlobalVariable.h"
#include "TES3GameSetting.h"
#include "TES3MagicEffectController.h"
#include "TES3MobilePlayer.h"
#include "TES3Reference.h"
#include "TES3Region.h"
#include "TES3Sound.h"
#include "TES3Spell.h"
#include "TES3UIManager.h"
#include "TES3WorldController.h"
#include "TES3MobManager.h"

#include "NIBSAnimationManager.h"

#include "MWSEConfig.h"

#include "ReferenceTracker.h"

namespace TES3 {

	Cell* DataHandler::previousVisitedCell = nullptr;
	bool DataHandler::dontThreadLoad = false;
	bool DataHandler::suppressThreadLoad = false;

	//
	// MeshData
	//

	NI::Node* MeshData::loadMesh(const char* rawPath) {
		// Allow changing the desired mesh path.
		std::string meshPath = rawPath;
		if (mwse::lua::event::MeshLoadEvent::getEventEnabled()) {
			auto handle = mwse::lua::LuaManager::getInstance().getThreadSafeStateHandle();
			sol::table response = handle.triggerEvent(new mwse::lua::event::MeshLoadEvent(rawPath));
			if (response.valid()) {
				meshPath = response.get_or("path", rawPath);
			}
		}

		// Actually load the mesh. The load says whether it linked the model into the cache.
		bool inserted = false;
		auto mesh = loadNIF(meshPath.c_str(), inserted);

		// If this load added the model to the cache, send off an event to 
		if (mesh && inserted && mwse::lua::event::MeshLoadedEvent::getEventEnabled()) {
			mwse::lua::LuaManager::getInstance().getThreadSafeStateHandle().triggerEvent(new mwse::lua::event::MeshLoadedEvent(meshPath.c_str(), mesh));
		}

		return mesh;
	}

	std::mutex MeshData::NIFsMutex;
	std::atomic<unsigned int> MeshData::NIFsLockCalls;
	std::atomic<unsigned int> MeshData::NIFsLockContended;

	std::unique_lock<std::mutex> MeshData::lockNIFs() {
		std::unique_lock<std::mutex> lock(NIFsMutex, std::try_to_lock);
		++NIFsLockCalls;
		if (!lock.owns_lock()) {
			// One line at the 1st, 10th, 100th, ... call that met another thread.
			const auto contended = ++NIFsLockContended;
			for (auto power = 1u; power <= contended; power *= 10) {
				if (power == contended) {
					mwse::log::getLog() << "[MWSE] Model cache lock: " << contended << " waits of " << NIFsLockCalls.load() << " calls." << std::endl;
					break;
				}
			}
			lock.lock();
		}
		return lock;
	}

	MeshData::NIF* MeshData::findNIF(const char* path) const {
		for (auto node = NIFs->buckets[NIFs->hashKey(path)]; node; node = node->nextNode) {
			if (NIFs->compareKey(path, node->key)) {
				return node->value;
			}
		}
		return nullptr;
	}

	MeshData::NIFMap::Node** MeshData::findNIFLink(const NI::Node* rootNode) const {
		for (size_t bucket = 0; bucket < NIFs->bucketCount; ++bucket) {
			for (auto link = &NIFs->buckets[bucket]; *link; link = &(*link)->nextNode) {
				if ((*link)->value->rootNode == rootNode) {
					return link;
				}
			}
		}
		return nullptr;
	}

	const auto TES3_MeshData_NIF_ctor = reinterpret_cast<MeshData::NIF * (__thiscall*)(MeshData::NIF*, const char*)>(0x4ED6C0);
	const auto TES3_MeshData_NIF_dtor = reinterpret_cast<void(__thiscall*)(MeshData::NIF*)>(0x4EDB70);

	NI::Node* MeshData::loadNIF(const char* path) {
		bool inserted = false;
		return loadNIF(path, inserted);
	}

	NI::Node* MeshData::loadNIF(const char* path, bool& inserted) {
		inserted = false;

		// A hit: the find and the count change are one hold, so that a release cannot free the entry between them.
		{
			const auto lock = lockNIFs();
			if (const auto existing = findNIF(path)) {
				++existing->useCount;
				return existing->rootNode;
			}
		}

		// A miss: the parse runs outside the lock. The engine does not free an entry with no root, and nor do we.
		const auto parsed = se::memory::_new<NIF>();
		if (!parsed || !TES3_MeshData_NIF_ctor(parsed, path)->rootNode) {
			return nullptr;
		}

		// The node and its key are made before the lock, so that the hold has no allocation in it.
		const auto node = se::memory::_new<NIFMap::Node>();
		const char* key = path;
		NIF* value = parsed;
		NIFs->makeKeyValuePair(&node->keyValuePair, key, value);

		// Another thread can have parsed the same model meanwhile. Then its entry stays, and our parse is released.
		NIF* existing = nullptr;
		NI::Node* rootNode = nullptr;
		{
			const auto lock = lockNIFs();
			existing = findNIF(path);
			if (existing) {
				++existing->useCount;
				rootNode = existing->rootNode;
			}
			else {
				const auto bucket = NIFs->hashKey(key);
				node->nextNode = NIFs->buckets[bucket];
				NIFs->buckets[bucket] = node;
				++NIFs->count;
				rootNode = parsed->rootNode;
				inserted = true;
			}
		}

		if (existing) {
			NIFs->deleteKeyValuePair(&node->keyValuePair);
			se::memory::_delete(node);
			TES3_MeshData_NIF_dtor(parsed);
			se::memory::_delete(parsed);
		}

		return rootNode;
	}

	MeshData::NIFMap::Node* MeshData::releaseNIFLink(NIFMap::Node** link) {
		const auto node = *link;
		if (--node->value->useCount != 0) {
			return nullptr;
		}

		*link = node->nextNode;
		--NIFs->count;
		return node;
	}

	void MeshData::destroyNIFNode(NIFMap::Node* unlinked) {
		const auto entry = unlinked->value;
		NIFs->deleteKeyValuePair(&unlinked->keyValuePair);
		se::memory::_delete(unlinked);
		TES3_MeshData_NIF_dtor(entry);
		se::memory::_delete(entry);
	}

	bool MeshData::releaseNIF(NI::Node* rootNode) {
		if (!rootNode) {
			return false;
		}

		NIFMap::Node* unlinked = nullptr;
		{
			const auto lock = lockNIFs();
			const auto link = findNIFLink(rootNode);
			if (!link) {
				return false;
			}

			unlinked = releaseNIFLink(link);
		}

		// The key, the node and the model are freed outside the lock. Freeing a model can release another through this function.
		if (unlinked) {
			destroyNIFNode(unlinked);
		}
		return true;
	}

	MeshData::NIFMap::Node** MeshData::findNIFLink(const char* path) const {
		for (auto link = &NIFs->buckets[NIFs->hashKey(path)]; *link; link = &(*link)->nextNode) {
			if (NIFs->compareKey(path, (*link)->key)) {
				return link;
			}
		}
		return nullptr;
	}

	bool MeshData::releaseByFilePath(const char* path) {
		// The model half. A path that names a model never reaches the keyframe half, as in the engine.
		NIFMap::Node* unlinked = nullptr;
		{
			const auto lock = lockNIFs();
			const auto link = findNIFLink(path);
			if (link) {
				unlinked = releaseNIFLink(link);
				if (!unlinked) {
					return true;
				}
			}
		}

		if (unlinked) {
			destroyNIFNode(unlinked);
			return true;
		}

		// The keyframe half: the find, the count change and the unlink are one hold, as in ReleaseKF (0x4EE720).
		KeyframeMap::Node* unlinkedKF = nullptr;
		KeyframeDefinition* kfData = nullptr;
		{
			const auto lock = lockKFs();
			const auto link = findKFLink(path);
			if (!link || !(*link)->value) {
				return false;
			}

			kfData = (*link)->value;
			unlinkedKF = releaseKFLink(link);
			if (!unlinkedKF) {
				return true;
			}
		}

		destroyKFNode(unlinkedKF);
		destroyKeyframes(kfData);
		return true;
	}

	struct LoadTempMeshNode {
		const char* path;
		NI::Pointer<NI::Node> mesh;
		LoadTempMeshNode* nextNode;

		LoadTempMeshNode(const char* path) {
			const auto ctor = reinterpret_cast<void(__thiscall*)(LoadTempMeshNode*, const char*)>(0x4ED6C0);
			ctor(this, path);
		}

		~LoadTempMeshNode() {
			const auto dtor = reinterpret_cast<void(__thiscall*)(LoadTempMeshNode*)>(0x4EDB70);
			dtor(this);
		}
	};
	static_assert(sizeof(LoadTempMeshNode) == sizeof(NI::HashMap<char*, NI::Pointer<NI::AVObject>>::Node), "Temp mesh load node size mismatch!");

	NI::Pointer<NI::Node> MeshData::loadMeshUncached(const char* rawPath) {
		// Allow changing the desired mesh path.
		std::string meshPath = rawPath;
		if (mwse::lua::event::MeshLoadEvent::getEventEnabled()) {
			auto handle = mwse::lua::LuaManager::getInstance().getThreadSafeStateHandle();
			sol::table response = handle.triggerEvent(new mwse::lua::event::MeshLoadEvent(rawPath));
			if (response.valid()) {
				meshPath = response.get_or("path", rawPath);
			}
		}

		// Actually load the mesh.
		auto mesh = LoadTempMeshNode(meshPath.c_str()).mesh;

		// If the loaded mesh count increased, send off an event to 
		if (mesh && mwse::lua::event::MeshLoadedEvent::getEventEnabled()) {
			mwse::lua::LuaManager::getInstance().getThreadSafeStateHandle().triggerEvent(new mwse::lua::event::MeshLoadedEvent(meshPath.c_str(), mesh));
		}

		return mesh;
	}

	KeyframeDefinition* MeshData::loadKeyframes(const char* path, const char* sequenceName) {
		// Allow changing the desired mesh path.
		std::string keyframesPath = path;
		std::string sequenceString = sequenceName;

		if (mwse::lua::event::KeyframesLoadEvent::getEventEnabled()) {
			auto handle = mwse::lua::LuaManager::getInstance().getThreadSafeStateHandle();
			sol::table response = handle.triggerEvent(new mwse::lua::event::KeyframesLoadEvent(path, sequenceName));
			if (response.valid()) {
				keyframesPath = response.get_or("path", path);
				sequenceString = response.get_or("sequenceName", path);
			}
		}

		path = keyframesPath.c_str();
		sequenceName = sequenceString.c_str();

		auto keyframeDefinition = loadAnimKF(path, sequenceName);
		if (keyframeDefinition && mwse::lua::event::KeyframesLoadedEvent::getEventEnabled()) {
			mwse::lua::LuaManager::getInstance().getThreadSafeStateHandle().triggerEvent(
				new mwse::lua::event::KeyframesLoadedEvent(path, sequenceName, keyframeDefinition)
			);
		}

		return keyframeDefinition;
	}

	const auto TES3_MeshData_releaseMesh = reinterpret_cast<bool (__thiscall*)(MeshData*, NI::Node*)>(0x4EE5B0);
	bool MeshData::releaseMesh(NI::Node* rootNode) {
		return TES3_MeshData_releaseMesh(this, rootNode);
	}

	std::mutex MeshData::KFsMutex;
	std::atomic<unsigned int> MeshData::KFsLockCalls;
	std::atomic<unsigned int> MeshData::KFsLockContended;

	std::unique_lock<std::mutex> MeshData::lockKFs() {
		std::unique_lock<std::mutex> lock(KFsMutex, std::try_to_lock);
		++KFsLockCalls;
		if (!lock.owns_lock()) {
			// One line at the 1st, 10th, 100th, ... call that met another thread.
			const auto contended = ++KFsLockContended;
			for (auto power = 1u; power <= contended; power *= 10) {
				if (power == contended) {
					mwse::log::getLog() << "[MWSE] Keyframe map lock: " << contended << " waits of " << KFsLockCalls.load() << " calls." << std::endl;
					break;
				}
			}
			lock.lock();
		}
		return lock;
	}

	MeshData::KeyframeMap::Node** MeshData::findKFLink(const char* path) const {
		for (auto link = &KFs->buckets[KFs->hashKey(path)]; *link; link = &(*link)->nextNode) {
			if (KFs->compareKey(path, (*link)->key)) {
				return link;
			}
		}
		return nullptr;
	}

	MeshData::KeyframeMap::Node* MeshData::releaseKFLink(KeyframeMap::Node** link) {
		const auto node = *link;
		if (--node->value->refCount != 0) {
			return nullptr;
		}

		*link = node->nextNode;
		--KFs->count;
		return node;
	}

	void MeshData::destroyKFNode(KeyframeMap::Node* unlinked) {
		KFs->deleteKeyValuePair(&unlinked->keyValuePair);
		se::memory::_delete(unlinked);
	}

	void MeshData::destroyKeyframes(KeyframeDefinition* kfData) {
		// The names, the sequences and the groups, then the extended members, then the block.
		kfData->dtor();
		se::memory::_delete(kfData);
	}

	KeyframeDefinition* MeshData::loadAnimKF(const char* path, const char* sequenceName) {
		// A hit: the find and the count change are one hold, so that a release cannot free the entry between them.
		{
			const auto lock = lockKFs();
			const auto link = findKFLink(path);
			if (link && (*link)->value) {
				const auto existing = (*link)->value;
				++existing->refCount;
				return existing;
			}
		}

		// A miss: the parse runs outside the lock. A parse with no lower sequence is returned and not linked, as in the engine.
		const auto parsed = se::memory::_new<KeyframeDefinition>();
		const auto newKF = parsed ? parsed->ctor(path, sequenceName) : nullptr;
		if (!newKF || !newKF->sequences[0]) {
			return newKF;
		}

		// The node and its key are made before the lock, so that the hold has no allocation in it.
		const auto node = se::memory::_new<KeyframeMap::Node>();
		const char* key = path;
		KeyframeDefinition* value = newKF;
		KFs->makeKeyValuePair(&node->keyValuePair, key, value);

		// Another thread can have parsed the same file meanwhile. Then its entry stays, and our parse is freed.
		KeyframeDefinition* existing = nullptr;
		KeyframeMap::Node* replaced = nullptr;
		{
			const auto lock = lockKFs();
			const auto link = findKFLink(path);
			if (link && (*link)->value) {
				existing = (*link)->value;
				++existing->refCount;
			}
			else {
				// An entry with no file is taken out, as the engine replaced its pair.
				if (link) {
					replaced = *link;
					*link = replaced->nextNode;
					--KFs->count;
				}

				const auto bucket = KFs->hashKey(key);
				node->nextNode = KFs->buckets[bucket];
				KFs->buckets[bucket] = node;
				++KFs->count;
			}
		}

		if (replaced) {
			destroyKFNode(replaced);
		}

		if (existing) {
			destroyKFNode(node);
			destroyKeyframes(newKF);
			return existing;
		}

		return newKF;
	}

	void MeshData::retainKeyframes(KeyframeDefinition* kfData) {
		const auto lock = lockKFs();
		++kfData->refCount;
	}

	bool MeshData::releaseKeyframes(KeyframeDefinition* kfData) {
		if (!kfData) {
			return false;
		}

		// A failed load is never cached and has a count of 0. Only its caller holds it, so no lock is needed.
		if (kfData->refCount == 0 && !kfData->hasLowerSequence()) {
			kfData->destroyUncached();
			return true;
		}

		// The count change and the unlink are one hold. The entry is found by its file name, as in the engine.
		KeyframeMap::Node* unlinked = nullptr;
		bool found = false;
		{
			const auto lock = lockKFs();
			if (--kfData->refCount != 0) {
				return true;
			}

			const auto link = findKFLink(kfData->filename);
			if (link) {
				found = true;
				unlinked = *link;
				*link = unlinked->nextNode;
				--KFs->count;
			}
		}

		// The log line, the node and the file are handled outside the lock.
		if (found) {
			destroyKFNode(unlinked);
		}
		else {
			mwse::tes3::logAndShowError("File \"%s\" not released from the ModelLoader.\r\n", kfData->filename);
		}

		destroyKeyframes(kfData);
		return true;
	}

	//
	// GlobalHashContainer
	//

#if MWSE_CUSTOM_GLOBALS
	GlobalVariable* GlobalHashContainer::getVariable(const char* id) const {
		auto itt = cache.find(id);
		if (itt == cache.end()) {
			return nullptr;
		}
		return itt->second;
	}

	void GlobalHashContainer::addVariable(GlobalVariable* value) {
		variables.push_back(value);
		cache[value->name] = value;
	}

	void GlobalHashContainer::addVariableCacheOnly(GlobalVariable* value) {
		cache[value->name] = value;
	}
#endif

	//
	// NonDynamicData
	//

	const auto TES3_NonDynamicData_saveGame = reinterpret_cast<signed char(__thiscall*)(NonDynamicData*, const char*, const char*)>(0x4C4250);
	bool NonDynamicData::saveGame(const char* fileName, const char* saveName) {
		std::string eventFileName = fileName ? fileName : "";
		std::string eventSaveName = saveName;

		// Execute event. If the event blocked the call, bail.
		mwse::lua::LuaManager& luaManager = mwse::lua::LuaManager::getInstance();
		if (mwse::lua::event::SaveGameEvent::getEventEnabled()) {
			const auto stateHandle = luaManager.getThreadSafeStateHandle();
			sol::table eventData = stateHandle.triggerEvent(new mwse::lua::event::SaveGameEvent(saveName, fileName));
			if (eventData.valid() && eventData.get_or("block", false)) {
				return true;
			}

			// Fetch the names back from the event data, in case the event changed them.
			eventFileName = eventData["filename"];
			eventSaveName = eventData["name"];
		}

		luaManager.savePersistentTimers();

		bool saved = TES3_NonDynamicData_saveGame(this, eventFileName.c_str(), eventSaveName.c_str());

		luaManager.clearPersistentTimers();

		// Pass a follow-up event if we successfully saved.
		if (saved && mwse::lua::event::SavedGameEvent::getEventEnabled()) {
			luaManager.getThreadSafeStateHandle().triggerEvent(new mwse::lua::event::SavedGameEvent(eventSaveName.c_str(), eventFileName.c_str()));
		}

		return saved;
	}

	const auto TES3_NonDynamicData_loadGameInGame = reinterpret_cast<bool(__thiscall*)(NonDynamicData*, const char*)>(0x4C4800);
	LoadGameResult NonDynamicData::loadGame(const char* fileName) {
		// Execute event. If the event blocked the call, bail.
		mwse::lua::LuaManager& luaManager = mwse::lua::LuaManager::getInstance();
		std::string eventFileName = fileName ? fileName : "";

		if (mwse::lua::event::LoadGameEvent::getEventEnabled()) {
			const auto stateHandle = luaManager.getThreadSafeStateHandle();
			sol::table eventData = stateHandle.triggerEvent(new mwse::lua::event::LoadGameEvent(fileName));
			if (eventData.valid() && eventData.get_or("block", false)) {
				return LoadGameResult::Block;
			}

			// Fetch the names back from the event data, in case the event changed them.
			// Also add back in the .ess extension.
			eventFileName = eventData["filename"];
			eventFileName += ".ess";
		}

		// Bugfix: Preserve lowestZInCurrentCell when reloading a save in an interior cell.
		// The engine resets it to -FLT_MAX instead of recalculating it if the player is in the same cell before and after loading.
		float* pLowestZInCurrentCell = reinterpret_cast<float*>(0x7B217C);
		float previousLowestZInCurrentCell = *pLowestZInCurrentCell;

		// A saved game builds the scene nodes of its references before its own change of cell.
		bool loaded = false;
		{
			const DataHandler::CellLoadScope scope;
			loaded = TES3_NonDynamicData_loadGameInGame(this, eventFileName.c_str());
		}

		// Bugfix: In interior, restore previous lowestZInCurrentCell if has been reset.
		if (loaded && TES3::DataHandler::get()->currentInteriorCell != nullptr) {
			if (*pLowestZInCurrentCell == -FLT_MAX) {
				*pLowestZInCurrentCell = previousLowestZInCurrentCell;
			}
		}

		// Pass a follow-up event if we successfully loaded and clear timers.
		if (loaded) {
			DataHandler::previousVisitedCell = nullptr;
			luaManager.clearTimers();
			luaManager.restorePersistentTimers();

			if (mwse::lua::event::LoadedGameEvent::getEventEnabled()) {
				luaManager.getThreadSafeStateHandle().triggerEvent(new mwse::lua::event::LoadedGameEvent(eventFileName.c_str(), fileName == nullptr));
			}

			// Extra things we want to do if we're successfully loading.
			TES3::UI::setSuppressingHelpMenu(false);
		}

		// Update compatibility globals.
		const auto mwseBuildGlobal = TES3::DataHandler::get()->nonDynamicData->findGlobalVariable("MWSE_BUILD");
		if (mwseBuildGlobal) {
			mwseBuildGlobal->value = static_cast<float>(mwse::Configuration::BuildNumber);
		}

		return loaded ? LoadGameResult::Success : LoadGameResult::Failure;
	}

	const auto TES3_NonDynamicData_loadGameMainMenu = reinterpret_cast<bool(__thiscall*)(NonDynamicData*, const char*)>(0x4C4EB0);
	LoadGameResult NonDynamicData::loadGameMainMenu(const char* fileName) {
		// Execute event. If the event blocked the call, bail.
		mwse::lua::LuaManager& luaManager = mwse::lua::LuaManager::getInstance();
		std::string eventFileName = fileName ? fileName : "";

		if (mwse::lua::event::LoadGameEvent::getEventEnabled()) {
			const auto stateHandle = luaManager.getThreadSafeStateHandle();
			sol::table eventData = stateHandle.triggerEvent(new mwse::lua::event::LoadGameEvent(fileName));
			if (eventData.valid() && eventData.get_or("block", false)) {
				return LoadGameResult::Block;
			}

			// Fetch the names back from the event data, in case the event changed them.
			// Also add back in the .ess extension.
			eventFileName = eventData["filename"];
			eventFileName += ".ess";
		}

		bool loaded = false;
		{
			const DataHandler::CellLoadScope scope;
			loaded = TES3_NonDynamicData_loadGameMainMenu(this, eventFileName.c_str());
		}

		// Pass a follow-up event if we successfully loaded and clear timers.
		if (loaded) {
			DataHandler::previousVisitedCell = nullptr;
			luaManager.clearTimers();
			luaManager.restorePersistentTimers();

			if (mwse::lua::event::LoadedGameEvent::getEventEnabled()) {
				luaManager.getThreadSafeStateHandle().triggerEvent(new mwse::lua::event::LoadedGameEvent(eventFileName.c_str()));
			}

			// Extra things we want to do if we're successfully loading.
			TES3::UI::setSuppressingHelpMenu(false);
		}

		// Update compatibility globals.
		const auto mwseBuildGlobal = TES3::DataHandler::get()->nonDynamicData->findGlobalVariable("MWSE_BUILD");
		if (mwseBuildGlobal) {
			mwseBuildGlobal->value = static_cast<float>(mwse::Configuration::BuildNumber);
		}

		return loaded ? LoadGameResult::Success : LoadGameResult::Failure;
	}

	const auto TES3_NonDynamicData_resolveObject = reinterpret_cast<BaseObject * (__thiscall*)(NonDynamicData*, const char*)>(0x4B8B60);
	BaseObject* NonDynamicData::resolveObject(const char* id) {
		return TES3_NonDynamicData_resolveObject(this, id);
	}

	static bool shouldTryInstanceCloneId(const BaseObject* object) {
		if (object == nullptr) {
			return false;
		}

		const auto baseObject = object->getBaseObject();
		if (baseObject == nullptr) {
			return false;
		}

		return baseObject->objectType == ObjectType::Creature
			|| baseObject->objectType == ObjectType::Container
			|| baseObject->objectType == ObjectType::NPC;
	}

	static Reference* findFirstReferenceOfObjectInWorld(const PhysicalObject* object, bool skipDeleted) {
		const mwse::ReferenceTracker::Lock referenceLookupLock;
		if (object == nullptr) {
			return nullptr;
		}

		Reference* firstDeleted = nullptr;
		for (const auto reference : object->getReferences()) {
			if (reference == nullptr || reference->getCell() == nullptr) {
				continue;
			}

			if (!reference->getDeleted()) {
				return reference;
			}

			if (!skipDeleted && firstDeleted == nullptr) {
				firstDeleted = reference;
			}
		}

		return firstDeleted;
	}

	Reference* NonDynamicData::findFirstInstanceOfObjectId(const char* id) {
		if (id == nullptr) {
			return nullptr;
		}

		const auto object = resolveObject(id);
		if (object == nullptr) {
			return nullptr;
		}

		const auto physicalObject = object->asPhysicalObject();
		if (physicalObject == nullptr) {
			return nullptr;
		}

		auto result = findFirstReferenceOfObjectInWorld(physicalObject, false);
		if (result && !result->getDeleted()) {
			return result;
		}

		if (shouldTryInstanceCloneId(object)) {
			const auto cloneId = std::string(id) + "00000000";
			const auto cloneObject = resolveObject(cloneId.c_str());
			if (cloneObject == nullptr) {
				return result;
			}

			const auto cloneResult = findFirstReferenceOfObjectInWorld(cloneObject->asPhysicalObject(), false);
			if (cloneResult) {
				return cloneResult;
			}
		}

		return result;
	}

	Reference* NonDynamicData::findEntityInWorld(BaseObject* object) {
		if (object == nullptr) {
			return nullptr;
		}

		return findFirstReferenceOfObjectInWorld(object->asPhysicalObject(), false);
	}

	const auto TES3_NonDynamicData_resolveReferenceBySourceID = reinterpret_cast<Reference * (__thiscall*)(NonDynamicData*, unsigned int)>(0x4B9180);
	Reference* NonDynamicData::resolveReferenceBySourceID(unsigned int id) {
		return TES3_NonDynamicData_resolveReferenceBySourceID(this, id);
	}

	Spell* NonDynamicData::getSpellById(const char* id) {
		for (const auto spell : *spellsList) {
			if (_stricmp(id, spell->objectID) == 0) {
				return spell;
			}
		}
		return nullptr;
	}

	const auto TES3_NonDynamicData_findScriptByName = reinterpret_cast<Script * (__thiscall*)(NonDynamicData*, const char*)>(0x4BA700);
	Script* NonDynamicData::findScriptByName(const char* name) {
		return TES3_NonDynamicData_findScriptByName(this, name);
	}

	const auto TES3_NonDynamicData_findGlobalVariable = reinterpret_cast<GlobalVariable * (__thiscall*)(NonDynamicData*, const char*)>(0x4BA820);
	GlobalVariable* NonDynamicData::findGlobalVariable(const char* name) const {
#if MWSE_CUSTOM_GLOBALS
		return globals->getVariable(name);
#else
		return TES3_NonDynamicData_findGlobalVariable(this, name);
#endif
	}

	const auto TES3_NonDynamicData_findDialogue = reinterpret_cast<Dialogue * (__thiscall*)(NonDynamicData*, const char*)>(0x4BA8D0);
	Dialogue* NonDynamicData::findDialogue(const char* name) {
		return TES3_NonDynamicData_findDialogue(this, name);
	}

	bool NonDynamicData::addSound(Sound* sound) {
		if (findSound(sound->getObjectID())) {
			return false;
		}

		sounds->push_back(sound);
		return true;
	}

	const auto TES3_NonDynamicData_findSound = reinterpret_cast<Sound * (__thiscall*)(NonDynamicData*, const char*)>(0x4BA7A0);
	Sound* NonDynamicData::findSound(const char* id) {
		return TES3_NonDynamicData_findSound(this, id);
	}

	const auto TES3_NonDynamicData_getSoundGeneratorSound = reinterpret_cast<Sound * (__thiscall*)(NonDynamicData*, Actor*, int)>(0x4C7E60);
	Sound* NonDynamicData::getSoundGeneratorSound(Actor* actor, int index) {
		return TES3_NonDynamicData_getSoundGeneratorSound(this, actor, index);
	}

	const auto TES3_NonDynamicData_findClass = reinterpret_cast<Class * (__thiscall*)(NonDynamicData*, const char*)>(0x4BA6B0);
	Class* NonDynamicData::findClass(const char* id) {
		return TES3_NonDynamicData_findClass(this, id);
	}

	const auto TES3_NonDynamicData_findRace = reinterpret_cast<Race * (__thiscall*)(NonDynamicData*, const char*)>(0x4BA5C0);
	Race* NonDynamicData::findRace(const char* id) {
		return TES3_NonDynamicData_findRace(this, id);
	}

	const auto TES3_NonDynamicData_findFaction = reinterpret_cast<Faction * (__thiscall*)(NonDynamicData*, const char*)>(0x4BA750);
	Faction* NonDynamicData::findFaction(const char* id) {
		return TES3_NonDynamicData_findFaction(this, id);
	}

	static Reference* findFirstReferenceOfObjectInCell(PhysicalObject* object, const Cell* cell, bool skipDeleted) {
		const mwse::ReferenceTracker::Lock referenceLookupLock;
		if (object == nullptr || cell == nullptr) {
			return nullptr;
		}

		for (const auto reference : object->getReferences()) {
			if (reference == nullptr || reference->getCell() != cell) {
				continue;
			}

			if (skipDeleted && reference->getDeleted()) {
				continue;
			}

			return reference;
		}

		return nullptr;
	}

	static Reference* findClosestInteriorReferenceOfObjectInList(const ReferenceList& references, PhysicalObject* object, std::vector<Cell*>& linkedInteriorCells, std::unordered_set<const Cell*>& visitedCells, std::optional<NI::Point3>& linkedExteriorPosition) {
		const auto targetKey = mwse::ReferenceTracker::getLookupKey(object);
		for (const auto reference : references) {
			if (reference == nullptr) {
				continue;
			}

			const auto key = mwse::ReferenceTracker::getLookupKey(reference);
			if (key == nullptr) {
				continue;
			}

			if (key == targetKey) {
				return reference;
			}

			if (reference->baseObject->objectType != ObjectType::Door) {
				continue;
			}

			const auto travelDestination = reference->getAttachedTravelDestination();
			const auto destinationCell = travelDestination ? travelDestination->cell : nullptr;
			if (destinationCell == nullptr) {
				continue;
			}

			if (destinationCell->getIsInterior()) {
				if (!visitedCells.contains(destinationCell)) {
					linkedInteriorCells.push_back(destinationCell);
				}
				continue;
			}

			if (!linkedExteriorPosition.has_value() && travelDestination->destination != nullptr) {
				linkedExteriorPosition = travelDestination->destination->position;
			}
		}

		return nullptr;
	}

	static Reference* findClosestInteriorReferenceOfObject(PhysicalObject* object, Cell* cell, std::unordered_set<const Cell*>& visitedCells, std::optional<NI::Point3>& linkedExteriorPosition) {
		if (object == nullptr || cell == nullptr || !visitedCells.insert(cell).second) {
			return nullptr;
		}

		std::vector<Cell*> linkedInteriorCells;
		if (const auto result = findClosestInteriorReferenceOfObjectInList(cell->persistentRefs, object, linkedInteriorCells, visitedCells, linkedExteriorPosition)) {
			return result;
		}
		if (const auto result = findClosestInteriorReferenceOfObjectInList(cell->temporaryRefs, object, linkedInteriorCells, visitedCells, linkedExteriorPosition)) {
			return result;
		}
		if (const auto result = findClosestInteriorReferenceOfObjectInList(cell->actors, object, linkedInteriorCells, visitedCells, linkedExteriorPosition)) {
			return result;
		}

		for (const auto linkedCell : linkedInteriorCells) {
			const auto result = findClosestInteriorReferenceOfObject(object, linkedCell, visitedCells, linkedExteriorPosition);
			if (result != nullptr) {
				return result;
			}
		}

		return nullptr;
	}

	static int getExteriorGridSearchOrder(int referenceGridX, int referenceGridY, int searchGridX, int searchGridY) {
		const auto dx = referenceGridX - searchGridX;
		const auto dy = referenceGridY - searchGridY;
		const auto ring = std::max(std::abs(dx), std::abs(dy));
		if (ring == 0) {
			return 0;
		}

		if (dy == -ring && dx < ring) {
			return dx + ring;
		}
		if (dx == ring && dy < ring) {
			return 2 * ring + dy + ring;
		}
		if (dy == ring && dx > -ring) {
			return 4 * ring + ring - dx;
		}
		return 6 * ring + ring - dy;
	}

	Reference* NonDynamicData::findClosestExteriorReferenceOfObject(PhysicalObject* object, NI::Point3* position, bool searchForExteriorDoorMarker, int maxGridSearchRadius) {
		const mwse::ReferenceTracker::Lock referenceLookupLock;
		if (object == nullptr) {
			return nullptr;
		}

		const auto dataHandler = DataHandler::get();
		const auto currentInteriorCell = dataHandler ? dataHandler->currentInteriorCell : nullptr;
		if (!searchForExteriorDoorMarker && currentInteriorCell != nullptr) {
			std::unordered_set<const Cell*> visitedCells;
			std::optional<NI::Point3> linkedExteriorPosition;
			const auto result = findClosestInteriorReferenceOfObject(object, currentInteriorCell, visitedCells, linkedExteriorPosition);
			if (result != nullptr) {
				return result;
			}
			if (!linkedExteriorPosition.has_value()) {
				return nullptr;
			}

			return findClosestExteriorReferenceOfObject(object, &linkedExteriorPosition.value(), true, -1);
		}

		const auto searchGridX = position ? Cell::toGridCoord(position->x) : 0;
		const auto searchGridY = position ? Cell::toGridCoord(position->y) : 0;

		Reference* closest = nullptr;
		auto closestGridDistance = std::numeric_limits<int>::max();
		auto closestGridSearchOrder = std::numeric_limits<int>::max();

		for (const auto reference : object->getReferences()) {
			if (reference == nullptr || reference->getDeleted()) {
				continue;
			}

			const auto cell = reference->getCell();
			if (cell == nullptr || cell->getIsInterior()) {
				continue;
			}

			const auto gridX = cell->getGridX();
			const auto gridY = cell->getGridY();
			const auto gridDistance = std::max(std::abs(gridX - searchGridX), std::abs(gridY - searchGridY));
			if (maxGridSearchRadius >= 0 && gridDistance > maxGridSearchRadius) {
				continue;
			}

			const auto gridSearchOrder = getExteriorGridSearchOrder(gridX, gridY, searchGridX, searchGridY);
			if (closest == nullptr || gridDistance < closestGridDistance || (gridDistance == closestGridDistance && gridSearchOrder < closestGridSearchOrder)) {
				closest = reference;
				closestGridDistance = gridDistance;
				closestGridSearchOrder = gridSearchOrder;
			}
		}

		return closest;
	}

	const auto TES3_NonDynamicData_addNewObject = reinterpret_cast<signed char(__thiscall*)(NonDynamicData*, BaseObject*)>(0x4B8980);
	bool NonDynamicData::addNewObject(BaseObject* object) {
		return TES3_NonDynamicData_addNewObject(this, object);
	}

	const auto TES3_NonDynamicData_deleteObject = reinterpret_cast<void(__thiscall*)(NonDynamicData*, BaseObject*)>(0x4B8B20);
	void NonDynamicData::deleteObject(BaseObject* object) {
		// The engine's function takes the object out of the list of all objects, but spells are in a list of their own.
		if (object && object->objectType == ObjectType::Spell) {
			auto spell = static_cast<Spell*>(object);
			auto id = spell->getObjectID();
			allObjectsById->map->eraseKey(id);
			spellsList->erase_value(spell);
			spell->owningCollection.asSpellList = nullptr;
			return;
		}

		TES3_NonDynamicData_deleteObject(this, object);
	}

	const auto TES3_NonDynamicData_respawnContainers = reinterpret_cast<void(__thiscall*)(NonDynamicData*)>(0x4C3B00);
	void NonDynamicData::respawnContainers() {
		TES3_NonDynamicData_respawnContainers(this);
	}

	const auto TES3_NonDynamicData_getCellByGrid = reinterpret_cast<Cell * (__thiscall*)(NonDynamicData*, int, int)>(0x4BAA10);
	Cell* NonDynamicData::getCellByGrid(int x, int y) {
		return TES3_NonDynamicData_getCellByGrid(this, x, y);
	}

	Cell* NonDynamicData::getCellByPosition(float x, float y) {
		int cellX = Cell::toGridCoord(x);
		int cellY = Cell::toGridCoord(y);
		return getCellByGrid(cellX, cellY);
	}

	static std::unordered_map<std::string, Cell*> cellByNameCache;
	static std::recursive_mutex cellByNameCacheMutex;

	static std::string normalizeCellName(std::string_view name) {
		std::string normalized(name);
		se::string::to_lower(normalized);
		return normalized;
	}

	Cell* NonDynamicData::getCellByName(const char* name) {
		if (name == nullptr) {
			return nullptr;
		}

		const auto normalizedName = normalizeCellName(name);
		const std::scoped_lock lock(cellByNameCacheMutex);
		const auto cacheHit = cellByNameCache.find(normalizedName);
		if (cacheHit != cellByNameCache.end()) {
			return cacheHit->second;
		}

		if (cells != nullptr) {
			for (const auto cell : *cells) {
				const auto cellID = cell ? cell->getObjectID() : nullptr;
				if (cellID != nullptr && _stricmp(cellID, name) == 0) {
					cellByNameCache.emplace(normalizedName, cell);
					return cell;
				}
			}
		}

		return nullptr;
	}

	void NonDynamicData::clearCellNameCache(std::string_view name) {
		const std::scoped_lock lock(cellByNameCacheMutex);
		cellByNameCache.erase(normalizeCellName(name));
	}

	void NonDynamicData::clearCellNameCache(const Cell* cell) {
		if (cell == nullptr) {
			return;
		}

		const std::scoped_lock lock(cellByNameCacheMutex);
		std::erase_if(cellByNameCache, [=](const auto& p) { return p.second == cell; });
		clearCellNameCache(cell->getObjectID());
	}

	void NonDynamicData::clearCellNameCache(const Region* region) {
		if (region == nullptr) {
			const auto defaultCellName = DataHandler::get()->getGameSettingString(GMST::sDefaultCellname);
			clearCellNameCache(defaultCellName);
			return;
		}

		const auto name = region->getName();
		if (name == nullptr) {
			return;
		}

		clearCellNameCache(name);
	}

	const auto TES3_NonDynamicData_getRegionById = reinterpret_cast<Region * (__thiscall*)(NonDynamicData*, const char*)>(0x4BA610);
	Region* NonDynamicData::getRegion(const char* id) {
		return TES3_NonDynamicData_getRegionById(this, id);
	}

	MagicEffect* NonDynamicData::getMagicEffect(int id) {
		return magicEffects->getEffectObject(id);
	}

	const auto TES3_NonDynamicData_createReference = reinterpret_cast<Reference*(__thiscall*)(NonDynamicData*, PhysicalObject*, NI::Point3*, NI::Point3*, bool&, Reference*, Cell*)>(0x4C0E80);
	Reference* NonDynamicData::createReference(PhysicalObject* object, NI::Point3* position, NI::Point3* orientation, bool& cellWasCreated, Reference* existingReference, Cell* cell) {
		return TES3_NonDynamicData_createReference(this, object, position, orientation, cellWasCreated, existingReference, cell);
	}

	const auto TES3_NonDynamicData_showLocationOnMap = reinterpret_cast<void(__thiscall*)(TES3::NonDynamicData*, const char*)>(0x4C8480);
	void NonDynamicData::showLocationOnMap(const char* name) {
		auto idLength = strnlen_s(name, 32);
		for (auto cell : *cells) {
			if (cell->name && !cell->getIsInterior() && !cell->getIsMarkerDrawn()) {
				if (_strnicmp(cell->name, name, idLength) == 0) {
					drawCellMapMarker(cell);
				}
			}
		}
	}

	const auto TES3_NonDynamicData_drawCellMapMarker = reinterpret_cast<void(__thiscall*)(TES3::NonDynamicData*, TES3::Cell*, int)>(0x4C8540);
	void NonDynamicData::drawCellMapMarker(Cell* cell, int unused) {
		// Vanilla crash is patched in PatchUtil.cpp
		TES3_NonDynamicData_drawCellMapMarker(this, cell, unused);
	}

	const auto TES3_NonDynamicData_getBaseAnimationFile = reinterpret_cast<const char* (__thiscall*)(const TES3::NonDynamicData*, int, int)>(0x4C2720);
	const char* NonDynamicData::getBaseAnimationFile(int isFemale, int firstPerson) const {
		return TES3_NonDynamicData_getBaseAnimationFile(this, isFemale, firstPerson);
	}

	const auto TES3_NonDynamicData_getGameFile = reinterpret_cast<GameFile* (__thiscall*)(TES3::NonDynamicData*, const char*)>(0x4BAF80);
	GameFile* NonDynamicData::getGameFile(const char* name) {
		return TES3_NonDynamicData_getGameFile(this, name);
	}

	std::reference_wrapper<Skill[27]> NonDynamicData::getSkills() {
		return std::ref(skills);
	}

	std::span<GameFile*> NonDynamicData::getActiveMods() {
		return std::span(activeMods, activeModCount);
	}

	NI::IteratedList<GlobalVariable*>* NonDynamicData::getGlobalsList() const {
		if (globals == nullptr) {
			return nullptr;
		}

		return &globals->variables;
	}

	sol::table NonDynamicData::getMagicEffects_lua(sol::this_state ts) {
		sol::state_view state = ts;
		sol::table results = state.create_table();
		for (const auto& effect : magicEffects->effectObjects) {
			if (effect) {
				results[effect->id + 1] = effect;
			}
		}
		return results;
	}

	bool NonDynamicData::objectExists(std::string_view id) {
		return resolveObject(id.data()) != nullptr;
	}

	SRWLOCK NonDynamicData::ObjectListLock::listLock = SRWLOCK_INIT;
	std::atomic<bool> NonDynamicData::ObjectListLock::enabled = true;

	void NonDynamicData::ObjectListLock::setEnabled(bool enable) {
		enabled.store(enable);
	}

	bool NonDynamicData::ObjectListLock::isEnabled() {
		return enabled.load(std::memory_order_relaxed);
	}

	NonDynamicData::ObjectListLock::ObjectListLock(const void* collection, Access access) :
		held(isEnabled() && isObjectList(collection)),
		access(access)
	{
		if (!held) {
			return;
		}

		if (access == Access::Exclusive) {
			AcquireSRWLockExclusive(&listLock);
		}
		else {
			AcquireSRWLockShared(&listLock);
		}
	}

	NonDynamicData::ObjectListLock::~ObjectListLock() {
		if (!held) {
			return;
		}

		if (access == Access::Exclusive) {
			ReleaseSRWLockExclusive(&listLock);
		}
		else {
			ReleaseSRWLockShared(&listLock);
		}
	}

	bool NonDynamicData::isObjectList(const void* collection) {
		const auto dataHandler = DataHandler::get();
		const auto nonDynamicData = dataHandler ? dataHandler->nonDynamicData : nullptr;
		return nonDynamicData && collection && collection == nonDynamicData->list;
	}

	Object* NonDynamicData::detachObjectList() {
		ObjectListLock lock(list, ObjectListLock::Access::Exclusive);
		const auto last = list->tail;
		list->count = 0;
		list->head = nullptr;
		list->tail = nullptr;
		return last;
	}

	//
	// DataHandler::ExteriorCellData
	//

	bool DataHandler::ExteriorCellData::isFullyLoaded() const {
		if (!cell) {
			return false;
		}

		if (state != ExteriorDataLoadingState::Loaded) {
			return false;
		}

		return true;
	}

	//
	// DataHandler
	//

	DataHandler* DataHandler::get() {
		return *reinterpret_cast<TES3::DataHandler**>(0x7C67E0);
	}

	NI::Point3 DataHandler::getLastExteriorPosition() const {
		if (currentInteriorCell && lastExteriorCellPositionX != INT_MAX && lastExteriorCellPositionY != INT_MAX) {
			const auto x = float(lastExteriorCellPositionX * TES3::Cell::exteriorGridWidth);
			const auto y = float(lastExteriorCellPositionY * TES3::Cell::exteriorGridWidth);
			return NI::Point3(x, y, 0.0f);
		}
		else {
			auto macp = TES3::WorldController::get()->getMobilePlayer();
			return macp->reference->position;
		}
	}

	float DataHandler::getLowestZInCurrentCell() const {
		return *reinterpret_cast<float*>(0x7B217C);
	}

	const auto TES3_NonDynamicData_getLandHeightAtPosition = reinterpret_cast<bool(__thiscall*)(const DataHandler*, const NI::Point3&, float*)>(0x48E410);
	bool DataHandler::getLandHeightAtPosition(const NI::Point3& position, float* out_height) const {
		return TES3_NonDynamicData_getLandHeightAtPosition(this, position, out_height);
	}

	sol::optional<float> DataHandler::getLandHeightAtPosition_lua(const NI::Point3& position) const {
		float result = 0.0f;
		if (!getLandHeightAtPosition(position, &result)) {
			return {};
		}
		return result;
	}

	const auto TES3_NonDynamicData_getLandNormalAtPosition = reinterpret_cast<bool(__thiscall*)(const DataHandler*, const NI::Point3&, NI::Point3&)>(0x48E530);
	bool DataHandler::getLandNormalAtPosition(const NI::Point3& position, NI::Point3& out_normal) const {
		return TES3_NonDynamicData_getLandNormalAtPosition(this, position, out_normal);
	}

	sol::optional<NI::Point3> DataHandler::getLandNormalAtPosition_lua(const NI::Point3& position) const {
		NI::Point3 normal;
		if (!getLandNormalAtPosition(position, normal)) {
			return {};
		}
		return normal;
	}

	const auto TES3_NonDynamicData_getLandShapeAtPosition = reinterpret_cast<NI::TriShape * (__thiscall*)(const DataHandler*, const NI::Point3&)>(0x48E660);
	NI::TriShape* DataHandler::getLandShapeAtPosition(const NI::Point3& position) const {
		return TES3_NonDynamicData_getLandShapeAtPosition(this, position);
	}

	const auto TES3_DataHandler_dtor = reinterpret_cast<void(__thiscall*)(DataHandler*)>(0x483C20);
	void DataHandler::dtor() {
		TES3_DataHandler_dtor(this);
	}

	const auto TES3_DataHandler_addSound = reinterpret_cast<void(__thiscall*)(DataHandler*, Sound*, Reference*, int, unsigned char, float, bool, int)>(0x48BD40);
	void DataHandler::addSound(Sound* sound, Reference* reference, int playbackFlags, unsigned char volume, float pitch, bool isVoiceover, int unknown) {
		if (sound == nullptr) {
			return;
		}

		if (mwse::lua::event::AddSoundEvent::getEventEnabled()) {
			auto& luaManager = mwse::lua::LuaManager::getInstance();
			const auto stateHandle = luaManager.getThreadSafeStateHandle();
			sol::table eventData = stateHandle.triggerEvent(new mwse::lua::event::AddSoundEvent(sound, reference, playbackFlags, volume, pitch, isVoiceover));
			if (eventData.valid()) {
				if (eventData.get_or("block", false)) {
					return;
				}

				// Override event data.
				sound = eventData["sound"];
				reference = eventData["reference"];
				volume = eventData["volume"];
				pitch = eventData["pitch"];
				isVoiceover = eventData["isVoiceover"];
			}
		}

		TES3_DataHandler_addSound(this, sound, reference, playbackFlags, volume, pitch, isVoiceover, unknown);
	}

	const auto TES3_DataHandler_addSoundById = reinterpret_cast<Sound * (__thiscall*)(DataHandler*, const char*, Reference*, int, unsigned char, float, int)>(0x48BCB0);
	Sound* DataHandler::addSoundById(const char* soundId, Reference* reference, int playbackFlags, unsigned char volume, float pitch, int unknown) {
		return TES3_DataHandler_addSoundById(this, soundId, reference, playbackFlags, volume, pitch, unknown);
	}

	const auto TES3_DataHandler_addTemporarySound = reinterpret_cast<void(__thiscall*)(DataHandler*, const char*, Reference*, int, int, float, bool, Sound*)>(0x48C2B0);
	void DataHandler::addTemporarySound(const char* path, Reference* reference, int playbackFlags, int volume, float pitch, bool isVoiceover, Sound* sound) {
		if (mwse::lua::event::AddTempSoundEvent::getEventEnabled()) {
			auto& luaManager = mwse::lua::LuaManager::getInstance();
			const auto stateHandle = luaManager.getThreadSafeStateHandle();
			sol::table eventData = stateHandle.triggerEvent(new mwse::lua::event::AddTempSoundEvent(path, reference, playbackFlags, volume, pitch, isVoiceover, sound));
			if (eventData.valid()) {
				if (eventData.get_or("block", false)) {
					return;
				}

				// Override event data.
				path = eventData.get_or<const char*>("path", path);
				reference = eventData["reference"];
				volume = eventData["volume"];
				pitch = eventData["pitch"];
				isVoiceover = eventData["isVoiceover"];
				sound = eventData["sound"];
			}
		}

		TES3_DataHandler_addTemporarySound(this, path, reference, playbackFlags, volume, pitch, isVoiceover, sound);
	}

	const auto TES3_DataHandler_getSoundPlaying = reinterpret_cast<SoundEvent * (__thiscall*)(DataHandler*, Sound*, Reference*)>(0x48BBD0);
	SoundEvent* DataHandler::getSoundPlaying(Sound* sound, Reference* reference) {
		return TES3_DataHandler_getSoundPlaying(this, sound, reference);
	}

	const auto TES3_Audio_setBufferVolume = reinterpret_cast<void(__stdcall*)(SoundBuffer*, unsigned char)>(0x4029F0);
	void DataHandler::adjustSoundVolume(Sound* sound, Reference* reference, unsigned char volume) {
		SoundEvent* e = getSoundPlaying(sound, reference);
		if (e) {
			// Active buffer differs between sounds and temp sounds
			SoundBuffer* buffer = e->soundBuffer ? e->soundBuffer : e->sound->soundBuffer;
			TES3_Audio_setBufferVolume(buffer, volume);
		}
	}

	const auto TES3_DataHandler_removeSound = reinterpret_cast<void(__thiscall*)(DataHandler*, Sound*, Reference*)>(0x48C0D0);
	void DataHandler::removeSound(Sound* sound, Reference* reference) {
		TES3_DataHandler_removeSound(this, sound, reference);
	}

	const auto TES3_DataHandler_loadSourceTexture = reinterpret_cast<NI::SourceTexture * (__thiscall*)(TES3::DataHandler*, const char*)>(0x48DB60);
	NI::Pointer<NI::SourceTexture> DataHandler::loadSourceTexture(const char* path) {
		return TES3_DataHandler_loadSourceTexture(this, path);
	}

	const auto TES3_DataHandler_setDisplayCellBorders = reinterpret_cast<void(__thiscall*)(TES3::DataHandler*, bool)>(0x48E0E0);
	void DataHandler::setDisplayCellBorders(bool display) {
		TES3_DataHandler_setDisplayCellBorders(this, display);
	}

	const auto TES3_DataHandler_setActorCollisionBoxesDisplay = reinterpret_cast<void(__thiscall*)(TES3::DataHandler*, bool, bool)>(0x48DCC0);
	void DataHandler::setActorCollisionBoxesDisplay(bool showActorDrawBounds, bool showWireframe) {
		TES3_DataHandler_setActorCollisionBoxesDisplay(this, showActorDrawBounds, showWireframe);
	}

	const auto TES3_DataHandler_updateLightingForReference = reinterpret_cast<void(__thiscall*)(TES3::DataHandler*, TES3::Reference*)>(0x485E40);
	void DataHandler::updateLightingForReference(Reference* reference) {
		TES3_DataHandler_updateLightingForReference(this, reference);
	}

	const auto TES3_DataHandler_updateCellThreadLoader = reinterpret_cast<int(__thiscall*)(DataHandler*, NI::Point3*)>(0x486620);
	int DataHandler::updateCellThreadLoader(NI::Point3* position) {
		return TES3_DataHandler_updateCellThreadLoader(this, position);
	}

	const auto TES3_DataHandler_addReferenceToSceneGraphAddScriptInstance = reinterpret_cast<void(__thiscall*)(DataHandler*, Reference*, NI::Node*, NI::Node*, int)>(0x486330);
	void DataHandler::addReferenceToSceneGraphAddScriptInstance(Reference* reference, NI::Node* staticsRoot, NI::Node* pickableRoot, int mode) {
		TES3_DataHandler_addReferenceToSceneGraphAddScriptInstance(this, reference, staticsRoot, pickableRoot, mode);
	}

	const auto TES3_DataHandler_loadExteriorCellRow = reinterpret_cast<void(__thiscall*)(DataHandler*, int, int)>(0x4873D0);
	void DataHandler::loadExteriorCellRow(int direction, int coordinate) {
		TES3_DataHandler_loadExteriorCellRow(this, direction, coordinate);
	}

	const auto TES3_DataHandler_waitForBackgroundThread = reinterpret_cast<void(__thiscall*)(DataHandler*)>(0x48EB10);
	void DataHandler::waitForBackgroundThread() {
		TES3_DataHandler_waitForBackgroundThread(this);
	}

	const auto TES3_DataHandler_unloadBufferedExteriorCell = reinterpret_cast<bool(__thiscall*)(DataHandler*, bool)>(0x48FA00);
	bool DataHandler::unloadBufferedExteriorCell(bool onlyWhenFull) {
		return TES3_DataHandler_unloadBufferedExteriorCell(this, onlyWhenFull);
	}

	const auto TES3_DataHandler_registerLoadedExteriorCell = reinterpret_cast<void(__thiscall*)(DataHandler*, Cell*)>(0x489EC0);
	void DataHandler::registerLoadedExteriorCell(Cell* cell) {
		TES3_DataHandler_registerLoadedExteriorCell(this, cell);
	}

	const auto TES3_DataHandler_updateLightingForExteriorCells = reinterpret_cast<void(__thiscall*)(TES3::DataHandler*)>(0x485C50);
	void DataHandler::updateLightingForExteriorCells() {
		TES3_DataHandler_updateLightingForExteriorCells(this);
	}

	const auto TES3_DataHandler_updateLightsBetweenCells = reinterpret_cast<void(__thiscall*)(TES3::DataHandler*, TES3::Cell*, TES3::Cell*)>(0x485A70);
	void DataHandler::updateLightsBetweenCells(Cell* cell, Cell* otherCell) {
		TES3_DataHandler_updateLightsBetweenCells(this, cell, otherCell);
	}

	// Incremental replacement for updateLightingForExteriorCells: on a clean 1-step exterior cross, relight
	// only the light-application pairs that touch a newly-loaded cell (the retained cells re-apply an
	// identical result and the dropped row self-cleans on unload), else fall back to the full relight.
	void DataHandler::relightExteriorCellsAfterCross() {
		constexpr auto InvalidGridCoord = 0x7FFFFFFF;  // sentinel: no prior cross / no leading edge on an axis
		static auto prevCenterX = InvalidGridCoord;
		static auto prevCenterY = InvalidGridCoord;

		const auto cx = centralGridX;
		const auto cy = centralGridY;
		const auto dx = cx - prevCenterX;
		const auto dy = cy - prevCenterY;
		const auto hasPreviousCenter = prevCenterX != InvalidGridCoord && prevCenterY != InvalidGridCoord;
		const auto movedNearby = dx || dy;
		const auto movedIncrementally = std::abs(dx) <= 1 && std::abs(dy) <= 1;
		const auto incremental = hasPreviousCenter && movedNearby && movedIncrementally;
		prevCenterX = cx;
		prevCenterY = cy;
		if (!incremental) {
			updateLightingForExteriorCells();  // first cross / teleport / >1-cell jump: full relight
			return;
		}

		// Leading edge: a column at gridX = cx +/- 1 and/or a row at gridY = cy +/- 1 (both for a diagonal).
		const auto newGridX = dx ? cx + dx : InvalidGridCoord;
		const auto newGridY = dy ? cy + dy : InvalidGridCoord;

		Cell* cells[9] = {};
		bool isNew[9] = {};
		for (auto i = 0u; i < 9u; ++i) {
			auto* ecd = exteriorCellData[i];
			if (!ecd || !ecd->isFullyLoaded()) {
				continue;
			}
			cells[i] = ecd->cell;
			isNew[i] = (dx != 0 && cells[i]->getGridX() == newGridX) || (dy != 0 && cells[i]->getGridY() == newGridY);
		}

		// Clean only the new cells' lights; retained cells keep their already-valid applied state.
		for (auto i = 0u; i < 9u; ++i) {
			if (!isNew[i]) {
				continue;
			}
			for (auto ref : cells[i]->actors) ref->detachDynamicLightFromAffectedNodes();
			for (auto ref : cells[i]->persistentRefs) ref->detachDynamicLightFromAffectedNodes();
			for (auto ref : cells[i]->temporaryRefs) ref->detachDynamicLightFromAffectedNodes();
		}

		// Re-apply only the (cell -> neighbour) pairs that touch a new cell. The grid is row-major over
		// a 3x3 block (index = row * 3 + col); neighbours are the in-bounds Moore neighbourhood incl. self.
		for (auto i = 0; i < 9; ++i) {
			if (!cells[i]) {
				continue;
			}
			const int col = i % 3, row = i / 3;
			for (int r = row - 1; r <= row + 1; ++r) {
				if (r < 0 || r > 2) {
					continue;
				}
				for (int c = col - 1; c <= col + 1; ++c) {
					if (c < 0 || c > 2) {
						continue;
					}
					const int j = r * 3 + c;
					if (cells[j] && (isNew[i] || isNew[j])) {
						updateLightsBetweenCells(cells[i], cells[j]);
					}
				}
			}
		}
	}

	const auto TES3_DataHandler_setDynamicLightingForReference = reinterpret_cast<void(__thiscall*)(DataHandler*, Reference*)>(0x485B00);
	void DataHandler::setDynamicLightingForReference(Reference* reference) {
		TES3_DataHandler_setDynamicLightingForReference(this, reference);
	}

	const auto TES3_updateDynamicLightingForPointLight = reinterpret_cast<void(__cdecl*)(NI::PointLight*, Cell*, int, int, int)>(0x4D2C20);
	void DataHandler::updateDynamicLightingForPointLight(NI::PointLight* light, Cell* cell, int radius, int lightFlags, int isTorch) {
		TES3_updateDynamicLightingForPointLight(light, cell, radius, lightFlags, isTorch);
	}

	const auto TES3_updateLightHelper = reinterpret_cast<void(__cdecl*)(NI::PointLight*, Reference*, int, int, int)>(0x4D32F0);
	void DataHandler::updateLightHelper(NI::PointLight* light, Reference* reference, int radius, int lightFlags, int highPriority) {
		TES3_updateLightHelper(light, reference, radius, lightFlags, highPriority);
	}

	const auto TES3_cellChange = reinterpret_cast<void(__cdecl*)(NI::Point3, NI::Point3, Cell*, int)>(0x45CEF0);
	unsigned int DataHandler::cellLoadDepth = 0;

	DataHandler::CellLoadScope::CellLoadScope() {
		cellLoadDepth++;
	}

	DataHandler::CellLoadScope::~CellLoadScope() {
		cellLoadDepth--;
	}

	const auto TES3_DataHandler_cellChangeToInterior = reinterpret_cast<void(__thiscall*)(DataHandler*, Cell*, NI::Point3*)>(0x489050);
	void DataHandler::cellChangeToInteriorInScope(Cell* cell, NI::Point3* position) {
		const CellLoadScope scope;
		TES3_DataHandler_cellChangeToInterior(this, cell, position);
	}

	const auto TES3_DataHandler_cellChangeToExterior = reinterpret_cast<void(__thiscall*)(DataHandler*, NI::Point3*)>(0x4897E0);
	void DataHandler::cellChangeToExteriorInScope(NI::Point3* position) {
		const CellLoadScope scope;
		TES3_DataHandler_cellChangeToExterior(this, position);
	}

	const auto TES3_DataHandler_loadStartingExteriorCells = reinterpret_cast<void(__thiscall*)(DataHandler*, NI::Point3*, bool)>(0x485610);
	void DataHandler::loadStartingExteriorCellsInScope(NI::Point3* position, bool flag) {
		const CellLoadScope scope;
		TES3_DataHandler_loadStartingExteriorCells(this, position, flag);
	}

	int DataHandler::updateCellThreadLoaderInScope(NI::Point3* position) {
		const CellLoadScope scope;
		return updateCellThreadLoader(position);
	}

	void DataHandler::installCellLoadScopes() {
		struct Wrap {
			DWORD site;
			DWORD engineFunction;
			DWORD wrap;
		};

		auto cellChangeToInterior = &DataHandler::cellChangeToInteriorInScope;
		auto cellChangeToExterior = &DataHandler::cellChangeToExteriorInScope;
		auto loadStartingExteriorCells = &DataHandler::loadStartingExteriorCellsInScope;
		const DWORD interiorWrap = *reinterpret_cast<DWORD*>(&cellChangeToInterior);
		const DWORD exteriorWrap = *reinterpret_cast<DWORD*>(&cellChangeToExterior);
		const DWORD startingWrap = *reinterpret_cast<DWORD*>(&loadStartingExteriorCells);

		// The engine's bulk loaders, at every call site. The three calls of updateCellThreadLoader are wrapped in PatchUtil.cpp.
		const Wrap wraps[] = {
			{ 0x41A58F, 0x489050, interiorWrap }, // initStartingCell, an interior start
			{ 0x45CC04, 0x489050, interiorWrap },
			{ 0x45CFBC, 0x489050, interiorWrap },
			{ 0x48D4E0, 0x489050, interiorWrap }, // testCellsCycle
			{ 0x5FB418, 0x489050, interiorWrap }, // game_startNewGame
			{ 0x45CC3D, 0x4897E0, exteriorWrap },
			{ 0x45CFF5, 0x4897E0, exteriorWrap },
			{ 0x48D507, 0x4897E0, exteriorWrap }, // testCellsCycle
			{ 0x41A6D6, 0x485610, startingWrap }, // initStartingCell, the exterior start of a new game
		};
		for (const auto& wrap : wraps) {
			if (!se::memory::genCallEnforced(wrap.site, wrap.engineFunction, wrap.wrap)) {
				mwse::log::getLog() << "[MWSE] The cell load depth is not held at 0x" << std::hex << wrap.site << std::dec << ": the call there is not the expected one." << std::endl;
			}
		}
	}

	bool DataHandler::isEngineAddress(const void* address) {
		static const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
		static const auto size = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew)->OptionalHeader.SizeOfImage;
		const auto value = reinterpret_cast<uintptr_t>(address);
		return value >= base && value < base + size;
	}

	void DataHandler::logCellChange(const std::string& text, const Cell* cell, const void* caller) {
		auto& output = mwse::log::getLog();
		output << "[MWSE] " << text;
		if (cell) {
			output << " Target cell '" << cell->getDisplayName() << "'.";
		}
		if (caller) {
			output << " Called from 0x" << std::hex << reinterpret_cast<uintptr_t>(caller) << std::dec << ".";
		}
		output << std::endl;
	}

	bool DataHandler::skipOffMainThread(const char* route, const Cell* cell, const void* caller) {
		if (mwse::native::Registry::get().isMainThread()) {
			return false;
		}

		std::ostringstream text;
		text << "Skipped " << route << " on thread " << GetCurrentThreadId() << " (off the main thread): a change of the player's cell belongs to the main thread.";
		logCellChange(text.str(), cell, caller);
		return true;
	}

	bool DataHandler::skipCellChangeOf(const char* route, const Reference* target, const Cell* cell, const void* caller) {
		if (skipOffMainThread(route, cell, caller)) {
			return true;
		}

		const auto worldController = WorldController::get();
		const auto mobilePlayer = worldController ? worldController->getMobilePlayer() : nullptr;
		if (!mobilePlayer || target != mobilePlayer->reference) {
			return false;
		}
		return skipCellChange(route, cell, caller);
	}

	bool DataHandler::skipCellChange(const char* route, const Cell* cell, const void* caller, bool engineLoadStep) {
		if (skipOffMainThread(route, cell, caller)) {
			return true;
		}
		if (cellLoadDepth == 0) {
			return false;
		}

		const bool fromEngine = isEngineAddress(caller);
		if (fromEngine && engineLoadStep) {
			// The change that a load of a saved game makes is a step of that load, whoever started the load
			// (tes3.loadGame holds the Lua state). It runs, and it is not logged.
			return false;
		}

		std::ostringstream text;
		if (fromEngine && !mwse::lua::LuaManager::currentThreadHoldsState()) {
			// The engine started this change itself, with no Lua running: it runs as in the unmodified game.
			text << "An engine change of the player's cell inside a cell load, on thread " << GetCurrentThreadId() << ", route " << route << ": not skipped.";
			logCellChange(text.str(), cell, caller);
			return false;
		}

		text << "Skipped " << route << " on thread " << GetCurrentThreadId() << " (inside a cell load): a change of the player's cell belongs outside a cell load.";
		logCellChange(text.str(), cell, caller);
		return true;
	}

	bool DataHandler::changePlayerCell(NI::Point3 position, NI::Point3 orientation, Cell* cell, bool updateCollision, bool gameLoad, const void* caller) {
		if (skipCellChange("the change of the player's cell", cell, caller ? caller : _ReturnAddress(), gameLoad)) {
			return false;
		}

		const auto previousCell = get()->currentCell;
		TES3_cellChange(position, orientation, cell, updateCollision);
		firePlayerCellChanged(previousCell, gameLoad);
		return true;
	}

	const auto TES3_cellChangeWithCompanions = reinterpret_cast<void(__cdecl*)(NI::Point3, NI::Point3, Cell*)>(0x45C9B0);
	bool DataHandler::changePlayerCellWithCompanions(NI::Point3 position, NI::Point3 orientation, Cell* cell, const void* caller) {
		if (skipCellChange("the change of the player's cell with companions", cell, caller ? caller : _ReturnAddress())) {
			return false;
		}

		const auto previousCell = get()->currentCell;
		TES3_cellChangeWithCompanions(position, orientation, cell);
		firePlayerCellChanged(previousCell, false);
		return true;
	}

	void DataHandler::firePlayerCellChanged(Cell* previousCell, bool gameLoad) {
		MwseNativePlayerCellChangedV1 packet = {};
		packet.structSize = sizeof(packet);
		packet.previousCell = previousCell;
		packet.cell = get()->currentCell;
		packet.gameLoad = gameLoad ? 1 : 0;
		mwse::native::Registry::get().playerCellChanged.fire(&packet);
	}

	static bool& TES3_COLLISION_DATA_RESETTING = *reinterpret_cast<bool*>(0x7C9A78);
	static bool& COLLISION_DATA_RESET_COLLISION_GROUPS = *reinterpret_cast<bool*>(0x7C9BCC);
	void DataHandler::updateCollisionGroupsForActiveCells(bool force, bool isResettingData, bool resetCollisionGroups) {
		TES3_COLLISION_DATA_RESETTING = isResettingData;
		COLLISION_DATA_RESET_COLLISION_GROUPS = resetCollisionGroups;
		updateCollisionGroupsForActiveCells_raw(force);
	}

	void DataHandler::updateCollisionGroupsForActiveCells_lua(sol::optional<bool> force, sol::optional<bool> isResettingData, sol::optional<bool> resetCollisionGroups) {
		updateCollisionGroupsForActiveCells(force.value_or(true), isResettingData.value_or(false), resetCollisionGroups.value_or(true));
	}

	const auto TES3_DataHandler_updateCollisionGroupsForActiveCells = reinterpret_cast<void(__thiscall*)(DataHandler*, bool)>(0x488950);
	void DataHandler::updateCollisionGroupsForActiveCells_raw(bool force) {
		TES3_DataHandler_updateCollisionGroupsForActiveCells(this, force);
	}

	const auto TES3_DataHandler_getClosestPrisonReferences = reinterpret_cast<void(__thiscall*)(DataHandler*, Reference**, Reference**)>(0x48EE30);
	void DataHandler::getClosestPrisonReferences(Reference** prisonMarker, Reference** stolenGoods) {
		TES3_DataHandler_getClosestPrisonReferences(this, prisonMarker, stolenGoods);
	}

	const auto TES3_DataHandler_isCellInMemory  = reinterpret_cast<bool(__thiscall*)(const DataHandler*, const Cell*, bool)>(0x484AF0);
	bool DataHandler::isCellInMemory(const Cell* cell, bool unknown) const {
		return TES3_DataHandler_isCellInMemory(this, cell, unknown);
	}

	std::tuple<int, int> DataHandler::getCellBufferSize() const {
		using gExteriorCellBufferSize = se::memory::ExternalGlobal<int, 0x7C9B48>;
		using gInteriorCellBufferSize = se::memory::ExternalGlobal<int, 0x7C9B10>;
		return { gInteriorCellBufferSize::get(), gExteriorCellBufferSize::get() };
	}

	const auto TES3_DataHandler_incrementLoadedRecords = reinterpret_cast<void(__thiscall*)(DataHandler*, int)>(0x48ED70);
	void DataHandler::incrementLoadedRecords(int count) {
		TES3_DataHandler_incrementLoadedRecords(this, count);
	}

	const auto TES3_DataHandler_getTotalLoadedRecordsFraction = reinterpret_cast<float(__thiscall*)(const DataHandler*)>(0x48ED90);
	float DataHandler::getTotalLoadedRecordsFraction() const {
		return TES3_DataHandler_getTotalLoadedRecordsFraction(this);
	}

	const auto TES3_DataHandler_findExteriorCellDataByState = reinterpret_cast<bool(__thiscall*)(DataHandler*, int, int*, int*, bool)>(0x4901F0);
	bool DataHandler::findExteriorCellDataByState(int state, int* out_relativeCellY, int* out_relativeCellX, bool background) {
		return TES3_DataHandler_findExteriorCellDataByState(this, state, out_relativeCellY, out_relativeCellX, background);
	}

	void DataHandler::publishPendingBorderSlots() {
		for (size_t i = 0; i < std::size(backgroundLoadExteriorCellData); ++i) {
			const auto slot = backgroundLoadExteriorCellData[i];
			if (!slot || slot->state != ExteriorDataLoadingState::PendingPublish) {
				continue;
			}

			// The cell loader reads the state as a whole dword. The interlocked store orders the
			// cell and the landscape before it.
			const auto stateDword = reinterpret_cast<volatile LONG*>(&slot->state);
			if (slot->landRenderData) {
				InterlockedExchange(stateDword, static_cast<LONG>(ExteriorDataLoadingState::CachedOrPending));
				continue;
			}

			const auto cell = slot->cell;
			mwse::log::getLog() << "[MWSE] Border cell slot " << i << " not published: no free landscape buffer entry (cell "
				<< (cell ? cell->getGridX() : 0) << ", " << (cell ? cell->getGridY() : 0) << ")." << std::endl;
			slot->cell = nullptr;
			InterlockedExchange(stateDword, static_cast<LONG>(ExteriorDataLoadingState::Unloaded));
		}
	}

	bool DataHandler::publishPendingBorderSlotsAndFind(int state, int* out_relativeCellY, int* out_relativeCellX, bool background) {
		publishPendingBorderSlots();
		return findExteriorCellDataByState(state, out_relativeCellY, out_relativeCellX, background);
	}

	std::reference_wrapper<DataHandler::ExteriorCellData* [9]> DataHandler::getExteriorCellData_lua() {
		return std::ref(exteriorCellData);
	}

	void DataHandler::rebuildActiveCellManagerBoundsUnderRoot(NI::Node* root) {
		if (root == nullptr) {
			return;
		}

		auto* storage = root->children.storage;
		auto endIndex = root->children.getEndIndex();

		for (size_t i = 0; i < endIndex; ++i) {
			auto* child = static_cast<NI::AVObject*>(storage[i]);
			if (child == nullptr) {
				continue;
			}

			if (!NI::BSAnimationManager::isExactType(child)) {
				continue;
			}

			auto* manager = static_cast<NI::BSAnimationManager*>(child);
			manager->vTable.asAVObject->updateWorldBound(manager);
		}

		root->vTable.asAVObject->updateWorldBound(root);
	}

	bool DataHandler::rebuildActiveCellManagerBounds() {
		const auto isBackgroundThreadRunning = *reinterpret_cast<volatile const bool*>(&backgroundThreadRunning);
		if (isBackgroundThreadRunning) {
			return false;
		}

		rebuildActiveCellManagerBoundsUnderRoot(worldObjectRoot);
		rebuildActiveCellManagerBoundsUnderRoot(worldPickObjectRoot);

		return true;
	}

	long DataHandler::getGameSettingLong(int id) const {
		return nonDynamicData->GMSTs[id]->value.asLong;
	}

	float DataHandler::getGameSettingFloat(int id) const {
		return nonDynamicData->GMSTs[id]->value.asFloat;
	}

	const char* DataHandler::getGameSettingString(int id) const {
		return nonDynamicData->GMSTs[id]->value.asString;
	}

}
