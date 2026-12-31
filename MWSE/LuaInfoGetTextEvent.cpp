#include "LuaInfoGetTextEvent.h"

#include "LuaManager.h"
#include "LuaUtil.h"

#include "TES3DialogueInfo.h"

namespace mwse::lua::event {
	InfoGetTextEvent::InfoGetTextEvent(TES3::DialogueInfo* info) :
		ObjectFilteredEvent("infoGetText", info),
		m_DialogueInfo(info)
	{

	}

	sol::table InfoGetTextEvent::createEventTable() {
		const auto stateHandle = LuaManager::getInstance().getThreadSafeStateHandle();
		auto& state = stateHandle.getState();
		auto eventData = state.create_table();

		eventData["info"] = m_DialogueInfo;
		eventData["loadOriginalText"] = getOriginalText;

		return eventData;
	}

	const char* InfoGetTextEvent::getOriginalText(sol::table self) {
		// Did we already find the text?
		sol::optional<const char*> cacheHit = self["_loadedOriginalText"];
		if (cacheHit) {
			return cacheHit.value();
		}

		setEventEnabled(false);
		auto text = self.get<TES3::DialogueInfo*>("info")->getText();
		self["_loadedOriginalText"] = text;
		setEventEnabled(true);
		return text;
	}

	bool InfoGetTextEvent::replaceText(TES3::DialogueInfo* info) {
		if (!getEventEnabled()) {
			return false;
		}

		const auto stateHandle = LuaManager::getInstance().getThreadSafeStateHandle();
		sol::object eventResult = stateHandle.triggerEvent(new InfoGetTextEvent(info));
		if (!eventResult.valid()) {
			return false;
		}

		sol::table eventData = eventResult;
		sol::object text = eventData["text"];
		if (!text.is<const char*>()) {
			return false;
		}

		TES3::DialogueInfo::setLastLoadedText(text.as<const char*>());
		return true;
	}
}
