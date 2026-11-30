return {
	type = "method",
	description = [[Use `playAnimationGroupForSection` instead.]],
	deprecated = true,
	arguments = {
		{ name = "animationGroup", type = "tes3.animationGroup", description = "The animation group to play. A value from [`tes3.animationGroup`](https://mwse.github.io/MWSE/references/animation-groups/) namespace." },
		{ name = "triIndex", type = "tes3.animationBodySection", description = "The body section on which to play the animation. A value from [`tes3.animationBodySection`](https://mwse.github.io/MWSE/references/animation-body-sections/) namespace." },
		{ name = "startFlag", type = "tes3.animationStartFlag", description = "A flag for starting the group with, using [`tes3.animationStartFlag`](https://mwse.github.io/MWSE/references/animation-start-flags/) constants." },
		{ name = "loopCount", type = "number", description = "If provided, the animation will repeat its loop section a given number of times. To make an animation play through once, set loopCount = 0, while -1 is used for infinite looping." }
	}
}
