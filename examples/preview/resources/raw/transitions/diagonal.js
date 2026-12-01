export function onTransition(ctx) {
  const { progress } = ctx.transition
  const sweep = progress ** 2 * (3 - 2 * progress)
  const overscan = 0.07 * Math.sin(Math.PI * progress)
  return {
    mode: "wipe",
    angleDegrees: -32,
    softness: 0.085,
    progress: sweep,
    from: { x: -overscan, y: -overscan, width: 1 + 2 * overscan, height: 1 + 2 * overscan },
    to: { x: 0, y: -overscan, width: 1 + overscan, height: 1 + 2 * overscan },
  }
}
