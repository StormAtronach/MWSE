return {
	type = "value",
	readOnly = true,
	description = [[The sequence groups of each animation source applied to this actor. The first three entries are the vanilla animation sources, and any additional entries are custom animation sources. Each sequence group holds the sequences for the lower, upper, and left arm body sections. The entries are only valid while the actor's animation data exists, so don't keep them after the actor is unloaded. The length doesn't change after you read this property. Read the property again after loading a new animation.]],
	valuetype = "tes3animationDataSequenceGroup[]",
}
