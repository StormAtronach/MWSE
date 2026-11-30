return {
	type = "function",
	description = [[Loads an animation file and applies its animation groups over the actor's current groups. Groups that aren't in the file keep their current animation, which can come from a custom file that was loaded earlier. The actor's model must be already loaded into memory to have its animations modified. The changes only persist until the actor is unloaded.

Calling this again with another file doesn't remove the earlier files. If several files have the same group, the file from the latest call is used. Calling this again with a file that is already loaded applies its groups again. If applying animations to the player, you should call this before every playAnimation so that your file's groups are used, even if another mod loaded the same groups. For NPCs under your mod's control, you only need to do it when the player enters the cell containing the NPC.

An actor can have up to 125 custom animation files. Files are not removed from this count until the actor is unloaded.

This raises an error if the file can't be loaded, has no animation groups, can't be set up for this actor, or would exceed the limit. Not every mismatch between a file and a skeleton is detected.

Calling this without a file argument resets the groups in the actor's default animation files. This also affects groups changed by other mods. Groups that are only in custom files don't change. Named animations stay available. The actor's skeleton and visible model don't change.]],
	arguments = {{
		name = "params",
		type = "table",
		tableParams = {
			{ name = "reference", type = "tes3mobileActor|tes3reference|string", description = "The reference to the actor that is having its animations modified." },
			{ name = "file", type = "string", optional = true, description = "The specified animation base file that will be loaded. e.g. For an animation composed of files anim.nif, xanim.nif and xanim.kf, you should pass file=\"anim.nif\". The animation target skeleton _must_ match the skeleton of the actor to work. i.e. 3rd person anims for NPCs and tes3.player, 1st person anims for firstPersonReference." },
		},
	}},
}
