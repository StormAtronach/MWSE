#include "NIRefCountLocks.h"

#include "Log.h"
#include "MemoryUtil.h"

namespace NI {
	// The exact sites: each stub has the other instructions of the span, unchanged, beside the locked count change. A
	// load, increment and store becomes `mov r,1; lock xadd [b+4],r; inc r`: r holds the new count and inc sets the
	// flags. No path after a span reads CF before it writes it (lock xadd writes CF, inc does not).
	const RefCountLocks::ExactSite RefCountLocks::exactSites[EXACT_SITE_COUNT] = {
		// inc [eax+4]; jmp short 0x6EBC51. The stub does lock inc [eax+4] and jumps to the target of that jump.
		{ 0x6EBC40, 5, 0x0C, { 0xFF, 0x40, 0x04, 0xEB, 0x0C }, 4, { 0xF0, 0xFF, 0x40, 0x04 }, "NiAVObject::CopyPropertyList" },
		// mov [esi],edi; inc [edi+4]
		{ 0x4058CE, 5, 0, { 0x89, 0x3E, 0xFF, 0x47, 0x04 }, 6, { 0x89, 0x3E, 0xF0, 0xFF, 0x47, 0x04 }, "NiPropertyList::AddHead" },
		// jz over the next two; mov [esi],ecx; inc [ecx+4]. The stub's jz lands on its own jump back.
		{ 0x405924, 7, 0, { 0x74, 0x05, 0x89, 0x0E, 0xFF, 0x41, 0x04 }, 8, { 0x74, 0x06, 0x89, 0x0E, 0xF0, 0xFF, 0x41, 0x04 }, "NiPropertyList::SetProperty" },
		// mov ecx,[eax+4]; inc ecx; mov [eax+4],ecx
		{ 0x6EADD1, 7, 0, { 0x8B, 0x48, 0x04, 0x41, 0x89, 0x48, 0x04 }, 11, { 0xB9, 0x01, 0x00, 0x00, 0x00, 0xF0, 0x0F, 0xC1, 0x48, 0x04, 0x41 }, "NiAVObject::GetProperty" },
		{ 0x6EAED7, 7, 0, { 0x8B, 0x48, 0x04, 0x41, 0x89, 0x48, 0x04 }, 11, { 0xB9, 0x01, 0x00, 0x00, 0x00, 0xF0, 0x0F, 0xC1, 0x48, 0x04, 0x41 }, "NiAVObject::RemoveProperty" },
		{ 0x6EAFB2, 7, 0, { 0x8B, 0x48, 0x04, 0x41, 0x89, 0x48, 0x04 }, 11, { 0xB9, 0x01, 0x00, 0x00, 0x00, 0xF0, 0x0F, 0xC1, 0x48, 0x04, 0x41 }, "NiAVObject::RemoveProperty" },
		// mov edx,[ebp+4]; lea edi,[ecx+88h]; inc edx; mov ecx,edi; mov [esp+34h],esp; mov [ebp+4],edx. The stub is reached
		// by a jump, so esp is the same.
		{ 0x47BE9C, 19, 0, { 0x8B, 0x55, 0x04, 0x8D, 0xB9, 0x88, 0x00, 0x00, 0x00, 0x42, 0x8B, 0xCF, 0x89, 0x64, 0x24, 0x34, 0x89, 0x55, 0x04 },
			23, { 0xBA, 0x01, 0x00, 0x00, 0x00, 0xF0, 0x0F, 0xC1, 0x55, 0x04, 0x42, 0x8D, 0xB9, 0x88, 0x00, 0x00, 0x00, 0x8B, 0xCF, 0x89, 0x64, 0x24, 0x34 },
			"game_enchantedTextureEffect_addGlossMapRecursive" },
		// mov eax,[edi+4]; inc eax; mov [edi+4],eax
		{ 0x6F3F31, 7, 0, { 0x8B, 0x47, 0x04, 0x40, 0x89, 0x47, 0x04 }, 11, { 0xB8, 0x01, 0x00, 0x00, 0x00, 0xF0, 0x0F, 0xC1, 0x47, 0x04, 0x40 }, "NiGeometry::SetModelData" },
		// mov ecx,[ebp+4]; inc ecx; mov eax,ecx; mov [ebp+4],ecx; dec eax; mov [ebp+4],eax: an increment and its release, then
		// jnz. MGE XE's texture upload patch can hold this site (TEXTURE_UPLOAD_SITE).
		{ 0x6BFD3B, 13, 0, { 0x8B, 0x4D, 0x04, 0x41, 0x8B, 0xC1, 0x89, 0x4D, 0x04, 0x48, 0x89, 0x45, 0x04 },
			22, { 0xB9, 0x01, 0x00, 0x00, 0x00, 0xF0, 0x0F, 0xC1, 0x4D, 0x04, 0x41, 0xB8, 0xFF, 0xFF, 0xFF, 0xFF, 0xF0, 0x0F, 0xC1, 0x45, 0x04, 0x48 },
			"NiDX8SourceTextureData_static::Create" },
		// mov ecx,[eax+4]; mov ebp,eax; inc ecx; mov [esp+10h],ebp; mov [eax+4],ecx
		{ 0x474281, 13, 0, { 0x8B, 0x48, 0x04, 0x8B, 0xE8, 0x41, 0x89, 0x6C, 0x24, 0x10, 0x89, 0x48, 0x04 },
			17, { 0xB9, 0x01, 0x00, 0x00, 0x00, 0xF0, 0x0F, 0xC1, 0x48, 0x04, 0x41, 0x8B, 0xE8, 0x89, 0x6C, 0x24, 0x10 }, "BodyPartManager::updateForReference" },
		{ 0x4742FA, 13, 0, { 0x8B, 0x48, 0x04, 0x8B, 0xE8, 0x41, 0x89, 0x6C, 0x24, 0x10, 0x89, 0x48, 0x04 },
			17, { 0xB9, 0x01, 0x00, 0x00, 0x00, 0xF0, 0x0F, 0xC1, 0x48, 0x04, 0x41, 0x8B, 0xE8, 0x89, 0x6C, 0x24, 0x10 }, "BodyPartManager::updateForReference" },
		// inc [esi+4]; mov ecx,[0x7C8B00]
		{ 0x47658B, 9, 0, { 0xFF, 0x46, 0x04, 0x8B, 0x0D, 0x00, 0x8B, 0x7C, 0x00 }, 10, { 0xF0, 0xFF, 0x46, 0x04, 0x8B, 0x0D, 0x00, 0x8B, 0x7C, 0x00 }, "BSMirroredNode::CreateClone" },
		// mov eax,[esi+4]; inc eax; pop edi; mov [esi+4],eax
		{ 0x6D29BA, 8, 0, { 0x8B, 0x46, 0x04, 0x40, 0x5F, 0x89, 0x46, 0x04 }, 12, { 0xB8, 0x01, 0x00, 0x00, 0x00, 0xF0, 0x0F, 0xC1, 0x46, 0x04, 0x40, 0x5F }, "NiParticles::UpdateEffectsDownward" },
		// mov eax,[ebx+4]; pop edi; inc eax; pop esi; mov [ebx+4],eax
		{ 0x6D2A70, 9, 0, { 0x8B, 0x43, 0x04, 0x5F, 0x40, 0x5E, 0x89, 0x43, 0x04 }, 13, { 0xB8, 0x01, 0x00, 0x00, 0x00, 0xF0, 0x0F, 0xC1, 0x43, 0x04, 0x40, 0x5F, 0x5E }, "NiParticles::UpdateEffectsDownward" },
		{ 0x6F4316, 8, 0, { 0x8B, 0x46, 0x04, 0x40, 0x5F, 0x89, 0x46, 0x04 }, 12, { 0xB8, 0x01, 0x00, 0x00, 0x00, 0xF0, 0x0F, 0xC1, 0x46, 0x04, 0x40, 0x5F }, "NiGeometry::UpdateEffectsDownward" },
		{ 0x6EB29B, 13, 0, { 0x8B, 0x48, 0x04, 0x8B, 0xE8, 0x41, 0x89, 0x6C, 0x24, 0x10, 0x89, 0x48, 0x04 },
			17, { 0xB9, 0x01, 0x00, 0x00, 0x00, 0xF0, 0x0F, 0xC1, 0x48, 0x04, 0x41, 0x8B, 0xE8, 0x89, 0x6C, 0x24, 0x10 }, "NiAVObject::PushLocalProperties" },
	};

	const RefCountLocks::Site RefCountLocks::sites[PATTERN_SITE_COUNT] = {
		{ 0x6FE39F, 5, "NiPropertyState::reset", "default alpha" },
		{ 0x6FE3BF, 5, "NiPropertyState::reset", "default fog" },
		{ 0x6FE3DF, 5, "NiPropertyState::reset", "default material" },
		{ 0x6FE3FF, 5, "NiPropertyState::reset", "default stencil" },
		{ 0x6FE41F, 5, "NiPropertyState::reset", "default texturing" },
		{ 0x6FE43F, 5, "NiPropertyState::reset", "default vertex colour" },
		{ 0x6FE45F, 5, "NiPropertyState::reset", "default wireframe" },
		{ 0x6FE475, 7, "NiPropertyState::reset", "the old zbuffer (release)" },
		{ 0x6FE489, 5, "NiPropertyState::reset", "default zbuffer" },
		{ 0x6FE49F, 7, "NiPropertyState::reset", "the old renderer specific (release)" },
		{ 0x6FE4B3, 5, "NiPropertyState::reset", "default renderer specific" },
		{ 0x6FE2E6, 7, "NiPropertyState::ctor_copy", "the old property (release)" },
		{ 0x6FE2FC, 5, "NiPropertyState::ctor_copy", "each property of the copied state" },
		{ 0x471B25, 5, "NiPointer::set", "the new object" },
		{ 0x471B12, 5, "NiPointer::set", "the old object (release)" },
		{ 0x40A886, 5, "NiPointer::dtor", "the object (release)" },
		{ 0x404630, 5, "NiObject::release", "the object (release)" },
		{ 0x6EB230, 5, "NiAVObject::PushLocalProperties", "the parent state" },
		{ 0x6EB30D, 15, "NiAVObject::PushLocalProperties", "the parent state (release)" },
		{ 0x6EB333, 5, "NiAVObject::PushLocalProperties", "the new state" },
		{ 0x6EB349, 7, "NiAVObject::PushLocalProperties", "the new state (release)" },
		{ 0x6C8D82, 5, "NiNode::UpdateProperties", "the state" },
		{ 0x6C8D94, 15, "NiNode::UpdateProperties", "the local state (release)" },
		{ 0x6C8E05, 7, "NiNode::UpdateProperties", "the state (release)" },
		{ 0x6F41F6, 7, "NiGeometry::UpdatePropertiesDownward", "the geometry's old state (release)" },
		{ 0x6F420F, 5, "NiGeometry::UpdatePropertiesDownward", "the geometry's state" },
		{ 0x6F4224, 15, "NiGeometry::UpdatePropertiesDownward", "the state argument (release)" },
		{ 0x6EB125, 5, "NiAVObject::UpdateProperties", "the state" },
		{ 0x6EB137, 13, "NiAVObject::UpdateProperties", "the local state (release)" },
		{ 0x6EB19A, 7, "NiAVObject::UpdateProperties", "the state (release)" },
		{ 0x6F3F5E, 7, "NiGeometry::pushStateToRenderer", "the old current property state (release)" },
		{ 0x6F3F6D, 10, "NiGeometry::pushStateToRenderer", "the shape's property state" },
		{ 0x6F3F88, 7, "NiGeometry::pushStateToRenderer", "the old current effect state (release)" },
		{ 0x6F3F97, 10, "NiGeometry::pushStateToRenderer", "the shape's effect state" },
		{ 0x6F5393, 7, "NiRenderer::BeginBatch", "the old current property state (release)" },
		{ 0x6F53A2, 10, "NiRenderer::BeginBatch", "the batch's property state" },
		{ 0x6F53BB, 7, "NiRenderer::BeginBatch", "the old current effect state (release)" },
		{ 0x6F53CA, 10, "NiRenderer::BeginBatch", "the batch's effect state" },
		{ 0x6A9EEB, 7, "NiDX8Renderer::dtor", "the current property state (release)" },
		{ 0x6EAC1A, 7, "NiAVObject::dtor", "the first property of the list (release)" },
		{ 0x430F83, 5, "NiPropertyList::getProperty (a folded getter)", "the returned object" },
	};

	// The modrm bytes of the [r+4] operand of a site's increment.
	static constexpr BYTE INCREMENT_MODRMS[] = { 0x40, 0x41, 0x45, 0x46, 0x47 };

	// The modrm bytes of [r+4] with reg eax in a plain release: r is ecx, ebp or esi.
	static constexpr BYTE PLAIN_RELEASE_MODRMS[] = { 0x41, 0x45, 0x46 };

	// The registers that hold the count in an interleaved release: edx, esi and edi.
	static constexpr BYTE INTERLEAVED_REGISTERS[] = { 2, 6, 7 };

	// The registers that hold the state in a store before an increment: esi and edi.
	static constexpr BYTE STORE_REGISTERS[] = { 6, 7 };

	static constexpr BYTE EDX = 2;

	template <size_t N>
	static bool contains(const BYTE(&values)[N], BYTE value) {
		return std::find(std::begin(values), std::end(values), value) != std::end(values);
	}

	void RefCountLocks::Stub::append(std::initializer_list<BYTE> bytes) {
		for (const auto byte : bytes) {
			if (size < MAX_SIZE) {
				code[size] = byte;
			}
			++size;
		}
	}

	void RefCountLocks::Stub::appendRelative(DWORD stubAddress, DWORD target) {
		const auto next = stubAddress + size + 4;
		const auto offset = target - next;
		append({ BYTE(offset), BYTE(offset >> 8), BYTE(offset >> 16), BYTE(offset >> 24) });
	}

	RefCountLocks::Stub RefCountLocks::buildStub(DWORD siteAddress, const BYTE* siteBytes, DWORD stubAddress) {
		Stub stub;
		const auto matched = buildIncrementOrDecrement(siteAddress, siteBytes, stubAddress, stub)
			|| buildPlainRelease(siteBytes, stub)
			|| buildStoreThenIncrement(siteBytes, stub)
			|| buildInterleavedRelease(siteBytes, stub);
		if (!matched) {
			return {};
		}

		// jmp back to the end of the site.
		stub.append({ 0xE9 });
		stub.appendRelative(stubAddress, siteAddress + stub.siteLength);
		if (stub.size > Stub::MAX_SIZE) {
			return {};
		}
		return stub;
	}

	// jz +3; inc dword [r+4] (5 bytes), or dec dword [ecx+4]; jnz +n (5 bytes).
	bool RefCountLocks::buildIncrementOrDecrement(DWORD siteAddress, const BYTE* siteBytes, DWORD stubAddress, Stub& stub) {
		if (siteBytes[0] == 0x74 && siteBytes[1] == 0x03 && siteBytes[2] == 0xFF && contains(INCREMENT_MODRMS, siteBytes[3]) && siteBytes[4] == 0x04) {
			// jz over the lock inc; lock inc dword [r+4]
			stub.append({ 0x74, 0x04, 0xF0, 0xFF, siteBytes[3], 0x04 });
			stub.siteLength = 5;
			return true;
		}

		if (siteBytes[0] == 0xFF && siteBytes[1] == 0x49 && siteBytes[2] == 0x04 && siteBytes[3] == 0x75) {
			const auto taken = siteAddress + 5 + DWORD(int(static_cast<signed char>(siteBytes[4])));
			// lock dec dword [ecx+4]; jnz taken
			stub.append({ 0xF0, 0xFF, 0x49, 0x04, 0x0F, 0x85 });
			stub.appendRelative(stubAddress, taken);
			stub.siteLength = 5;
			return true;
		}

		return false;
	}

	// mov eax, [r+4]; dec eax; mov [r+4], eax: 7 bytes before a jnz.
	bool RefCountLocks::buildPlainRelease(const BYTE* siteBytes, Stub& stub) {
		const auto modrm = siteBytes[1];
		const BYTE form[] = { 0x8B, modrm, 0x04, 0x48, 0x89, modrm, 0x04, 0x75 };
		if (!contains(PLAIN_RELEASE_MODRMS, modrm) || !std::equal(std::begin(form), std::end(form), siteBytes)) {
			return false;
		}

		// mov eax, -1; lock xadd [r+4], eax; dec eax
		stub.append({ 0xB8, 0xFF, 0xFF, 0xFF, 0xFF, 0xF0, 0x0F, 0xC1, modrm, 0x04, 0x48 });
		stub.siteLength = 7;
		return true;
	}

	// test r, r; mov [b+d8], r; jz +3; inc dword [r+4]: 10 bytes, r is esi or edi.
	bool RefCountLocks::buildStoreThenIncrement(const BYTE* siteBytes, Stub& stub) {
		const BYTE r = siteBytes[1] & 7;
		const auto store = siteBytes[3];
		const BYTE increment[] = { 0x74, 0x03, 0xFF, BYTE(0x40 | r), 0x04 };
		const auto matches = siteBytes[0] == 0x85
			&& contains(STORE_REGISTERS, r)
			&& siteBytes[1] == BYTE(0xC0 | (r << 3) | r)
			&& siteBytes[2] == 0x89
			&& store >> 6 == 1
			&& ((store >> 3) & 7) == r
			&& (store & 7) != 4
			&& std::equal(std::begin(increment), std::end(increment), siteBytes + 5);
		if (!matches) {
			return false;
		}

		// test r, r; mov [b+d8], r; jz over the lock inc; lock inc dword [r+4]
		stub.append({ siteBytes[0], siteBytes[1], siteBytes[2], siteBytes[3], siteBytes[4] });
		stub.append({ 0x74, 0x04, 0xF0, 0xFF, BYTE(0x40 | r), 0x04 });
		stub.siteLength = 10;
		return true;
	}

	// mov c, [eax+4]; mov ecx, eax; add eax, 4; dec c; (mov edx, c); test edx, edx; mov [eax], c: 15 bytes before a
	// jnz, or 13 when c is edx and the mov edx, c is absent.
	bool RefCountLocks::buildInterleavedRelease(const BYTE* siteBytes, Stub& stub) {
		const BYTE c = (siteBytes[1] >> 3) & 7;
		if (!contains(INTERLEAVED_REGISTERS, c)) {
			return false;
		}

		BYTE form[16] = {};
		size_t formLength = 0;
		const auto add = [&form, &formLength](std::initializer_list<BYTE> bytes) {
			for (const auto byte : bytes) {
				form[formLength++] = byte;
			}
		};
		add({ 0x8B, BYTE(0x40 | (c << 3)), 0x04, 0x8B, 0xC8, 0x83, 0xC0, 0x04, BYTE(0x48 + c) });
		if (c != EDX) {
			add({ 0x8B, BYTE(0xD0 + c) });
		}
		add({ 0x85, 0xD2, 0x89, BYTE(c << 3), 0x75 });
		if (!std::equal(form, form + formLength, siteBytes)) {
			return false;
		}

		// mov ecx, eax; mov c, -1; lock xadd [eax+4], c; dec c; add eax, 4; (mov edx, c); test edx, edx
		stub.append({ 0x8B, 0xC8, BYTE(0xB8 + c), 0xFF, 0xFF, 0xFF, 0xFF });
		stub.append({ 0xF0, 0x0F, 0xC1, BYTE(0x40 | (c << 3)), 0x04, BYTE(0x48 + c), 0x83, 0xC0, 0x04 });
		if (c != EDX) {
			stub.append({ 0x8B, BYTE(0xD0 + c) });
		}
		stub.append({ 0x85, 0xD2 });
		stub.siteLength = static_cast<unsigned int>(formLength - 1);
		return true;
	}

	RefCountLocks::Stub RefCountLocks::buildExactStub(const ExactSite& site, DWORD stubAddress) {
		if (site.length > EXACT_MAX_LENGTH || site.bodyLength > EXACT_MAX_BODY) {
			return {};
		}

		Stub stub;
		for (auto i = 0u; i < site.bodyLength; ++i) {
			stub.append({ site.body[i] });
		}

		// jmp back to the end of the site, or past it by exitDelta.
		stub.append({ 0xE9 });
		stub.appendRelative(stubAddress, site.address + site.length + site.exitDelta);
		if (stub.size > Stub::MAX_SIZE) {
			return {};
		}
		stub.siteLength = site.length;
		return stub;
	}

	RefCountLocks::ExactState RefCountLocks::exactState(const ExactSite& site, const BYTE* bytes) {
		if (site.length <= EXACT_MAX_LENGTH && std::equal(site.expected, site.expected + site.length, bytes)) {
			return ExactState::Game;
		}
		if (site.address == TEXTURE_UPLOAD_SITE && holdsTextureUploadPatch(bytes)) {
			return ExactState::TextureUploadPatch;
		}
		return ExactState::Other;
	}

	bool RefCountLocks::holdsTextureUploadPatch(const BYTE* bytes) {
		// MGE XE G7: mov edx, [esp+10h]; push edx; push ebp; push esi; mov eax, <MGE XE>; call eax; jmp short +8.
		// The old MGE XE: the same without the push ebp, and jmp short +9. -1 is the address of MGE XE, any value.
		static constexpr int G7_FORM[] = { 0x8B, 0x54, 0x24, 0x10, 0x52, 0x55, 0x56, 0xB8, -1, -1, -1, -1, 0xFF, 0xD0, 0xEB, 0x08 };
		static constexpr int OLD_FORM[] = { 0x8B, 0x54, 0x24, 0x10, 0x52, 0x56, 0xB8, -1, -1, -1, -1, 0xFF, 0xD0, 0xEB, 0x09 };
		const auto holds = [bytes](const auto& form) {
			return std::equal(std::begin(form), std::end(form), bytes, [](int expected, BYTE actual) {
				return expected < 0 || expected == actual;
			});
		};
		return holds(G7_FORM) || holds(OLD_FORM);
	}

	const RefCountLocks::Site* RefCountLocks::firstRefusedPatternSite() {
		for (const auto& site : sites) {
			if (buildStub(site.address, reinterpret_cast<const BYTE*>(site.address), 0).siteLength != site.length) {
				return &site;
			}
		}
		return nullptr;
	}

	const RefCountLocks::ExactSite* RefCountLocks::firstRefusedExactSite() {
		for (const auto& site : exactSites) {
			const auto state = exactState(site, reinterpret_cast<const BYTE*>(site.address));
			if (state == ExactState::Other || buildExactStub(site, 0).siteLength != site.length) {
				return &site;
			}
		}
		return nullptr;
	}

	void RefCountLocks::logRefusal(const char* group, DWORD address, unsigned int length, const char* what) {
		auto& log = mwse::log::getLog();
		log << "reference counts: the " << group << " sites are refused: the bytes at 0x" << std::hex << address << " (" << what << ") are";
		const auto bytes = reinterpret_cast<const BYTE*>(address);
		for (auto i = 0u; i < length; ++i) {
			log << " " << std::setw(2) << std::setfill('0') << int(bytes[i]);
		}
		log << std::dec << std::setfill(' ') << ", not the game's." << std::endl;
	}

	size_t RefCountLocks::install() {
		// Check every site of both groups before the first write.
		const auto refusedPattern = firstRefusedPatternSite();
		if (refusedPattern) {
			const auto what = std::string(refusedPattern->function) + ", " + refusedPattern->slot;
			logRefusal("pattern", refusedPattern->address, refusedPattern->length, what.c_str());
		}
		const auto refusedExact = firstRefusedExactSite();
		if (refusedExact) {
			logRefusal("exact", refusedExact->address, refusedExact->length, refusedExact->function);
		}

		const auto isUploadPatchHeld = [](const ExactSite& site) {
			return exactState(site, reinterpret_cast<const BYTE*>(site.address)) == ExactState::TextureUploadPatch;
		};
		const auto uploadPatchHeld = !refusedExact && std::any_of(std::begin(exactSites), std::end(exactSites), isUploadPatchHeld);
		const size_t lockedCount = (refusedPattern ? 0 : PATTERN_SITE_COUNT) + (refusedExact ? 0 : EXACT_SITE_COUNT - (uploadPatchHeld ? 1 : 0));
		if (lockedCount == 0) {
			mwse::log::getLog() << "reference counts: 0 of " << SITE_COUNT << " sites locked." << std::endl;
			return 0;
		}

		// One block for all stubs, never freed: pattern site i in slot i, exact site j in slot PATTERN_SITE_COUNT + j.
		const auto block = static_cast<BYTE*>(VirtualAlloc(nullptr, SITE_COUNT * Stub::MAX_SIZE, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
		if (block == nullptr) {
			mwse::log::getLog() << "reference counts: 0 of " << SITE_COUNT << " sites locked: no memory for the stubs (error " << GetLastError() << ")." << std::endl;
			return 0;
		}
		std::fill_n(block, SITE_COUNT * Stub::MAX_SIZE, BYTE(0xCC));

		auto& log = mwse::log::getLog();
		log << "reference counts: " << lockedCount << " of " << SITE_COUNT << " sites locked:" << std::hex;
		const auto stubAddressOf = [block](size_t slot) {
			return reinterpret_cast<DWORD>(block + slot * Stub::MAX_SIZE);
		};
		const auto lock = [&](size_t slot, DWORD siteAddress, unsigned int siteLength, const Stub& stub) {
			std::copy_n(stub.code, stub.size, block + slot * Stub::MAX_SIZE);
			se::memory::genJumpUnprotected(siteAddress, stubAddressOf(slot), siteLength);
			log << " 0x" << siteAddress;
		};

		if (!refusedPattern) {
			for (auto i = 0u; i < PATTERN_SITE_COUNT; ++i) {
				const auto& site = sites[i];
				lock(i, site.address, site.length, buildStub(site.address, reinterpret_cast<const BYTE*>(site.address), stubAddressOf(i)));
			}
		}

		if (!refusedExact) {
			for (auto j = 0u; j < EXACT_SITE_COUNT; ++j) {
				const auto& site = exactSites[j];
				if (isUploadPatchHeld(site)) {
					continue;
				}
				const auto slot = PATTERN_SITE_COUNT + j;
				lock(slot, site.address, site.length, buildExactStub(site, stubAddressOf(slot)));
			}
		}

		if (uploadPatchHeld) {
			log << "; 0x" << TEXTURE_UPLOAD_SITE << " holds MGE XE's texture upload patch";
		}
		log << std::dec << std::endl;

		DWORD oldProtect = 0;
		VirtualProtect(block, SITE_COUNT * Stub::MAX_SIZE, PAGE_EXECUTE_READ, &oldProtect);
		return lockedCount;
	}
}
