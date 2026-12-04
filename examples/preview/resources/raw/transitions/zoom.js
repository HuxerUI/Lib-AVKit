function centered(scale) {
  const inset = (1 - scale) * 0.5
  return { transform: { translation: { x: inset, y: inset }, scale: { width: scale, height: scale } } }
}

export function onTransition(ctx) {
  const { progress } = ctx.transition
  const blend = ctx.math.smoothstep(0.22, 0.72, progress)
  return {
    progress: blend,
    from: centered(1 + 1.18 * progress * progress),
    to: centered(1 + 0.52 * (1 - progress) ** 3),
  }
}
