return {
	type = "function",
	description = [[Plays a given animation group. Optional flags can be used to define how the group starts.

When 'group' is specified, the actor AI is paused while playing the animation, as if in an idle state. When one or more of 'lower', 'upper', or 'shield' are specified without 'group', the actor AI retains control, and the animations are layered. e.g. `tes3.playAnimation{reference = ..., upper = tes3.animationGroup.idle3, loopCount = 0}` will play the idle3 animation once (without looping) on the upper body, while the player or NPC is still able to walk around. Using 'upper' defers combat actions until the animation is done. Using 'shield' still allows combat actions.

As a special case, `tes3.playAnimation{reference = ..., group = 0}` returns control to the AI, as the AI knows that is the actor's neutral idle state.]],
	arguments = {{
		name = "params",
		type = "table",
		tableParams = {
			{ name = "reference", type = "tes3mobileActor|tes3reference|string", description = "The reference that will play the animation." },
			{ name = "group", type = "tes3.animationGroup|string", optional = true, description = "The animation group to start playing. Applies the animation to the whole body. This is either an id from 0 to 149, which maps to [`tes3.animationGroup`](https://mwse.github.io/MWSE/references/animation-groups/) constants, or the name of a named animation from a custom file loaded on this reference. Names ignore upper and lower case. Standard group names can't be used. A name that isn't loaded on this reference raises an error." },
			{ name = "lower", type = "tes3.animationGroup|string", optional = true, description = "Sets the animation group id or named animation for the lower body. This is used to combine different animations for each body section. Accepts the same values as `group`." },
			{ name = "upper", type = "tes3.animationGroup|string", optional = true, description = "Sets the animation group id or named animation for the upper body. This is used to combine different animations for each body section. Accepts the same values as `group`." },
			{ name = "shield", type = "tes3.animationGroup|string", optional = true, description = "Sets the animation group id or named animation for the shield arm. This is used to combine different animations for each body section. Accepts the same values as `group`." },
			{ name = "startFlag", type = "tes3.animationStartFlag", optional = true, default = "tes3.animationStartFlag.immediate", description = "A flag for starting the group with, using [`tes3.animationStartFlag`](https://mwse.github.io/MWSE/references/animation-start-flags/) constants." },
			{ name = "loopCount", type = "number", optional = true, default = -1, description = "If provided, the animation will repeat its loop section a given number of times. To make an animation play through once, set loopCount = 0. Defaults to infinite looping." },
			{ name = "mesh", type = "string", optional = true, description = "An animation file to load and apply before playing. Its groups are added in the same way as with the `file` parameter of [`tes3.loadAnimation`](https://mwse.github.io/MWSE/apis/tes3/#tes3loadanimation), so earlier custom files aren't removed. This raises an error if the file can't be loaded or has no animation groups. It doesn't raise an error if the file can't be set up for this actor or would exceed the limit of custom files. In that case the groups aren't changed, but a named animation that isn't loaded still raises an error. You can also use `tes3.loadAnimation` to reset the groups in the actor's default animation files." },
		},
	}},
}
