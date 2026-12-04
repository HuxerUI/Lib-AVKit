export function onTransition(ctx) {
  const { progress } = ctx.transition
  const sweep = progress ** 2 * (3 - 2 * progress)
  const overscan = 0.07 * Math.sin(Math.PI * progress)
  return {
    params: { angleDegrees: -32, softness: 0.085 },
    progress: sweep,
    from: { transform: { translation: { x: -overscan, y: -overscan }, scale: { width: 1 + 2 * overscan, height: 1 + 2 * overscan } } },
    to: { transform: { translation: { y: -overscan }, scale: { width: 1 + overscan, height: 1 + 2 * overscan } } },
  }
}
