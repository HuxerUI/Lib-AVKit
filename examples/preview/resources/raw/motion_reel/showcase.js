function camera(focus, zoom, x, y, roll) {
  return {
    transform: {
      translation: { x: x + focus.x * (1 - zoom), y: y + focus.y * (1 - zoom) },
      scale: { width: zoom, height: zoom },
      rotationDegrees: roll,
    },
  }
}

export function onTransition(ctx) {
  const time = ctx.transition.progress
  const progress = ctx.math.smoothstep(0.03, 0.97, time)
  const { mode, direction, focusX, focusY } = ctx.params
  const focus = { x: focusX, y: focusY }
  const lift = Math.sin(Math.PI * time)
  const exit = lift * ctx.math.smoothstep(0.10, 0.52, time)
  const entry = lift * (1 - ctx.math.smoothstep(0.44, 0.96, time))

  if (mode < 0.5) {
    return {
      progress,
      from: camera(focus, 1 + 0.52 * exit, -0.095 * exit * direction, 0.05 * exit, -8 * exit * direction),
      to: camera(focus, 1 + 0.42 * entry, 0.11 * entry * direction, -0.025 * entry, 7 * entry * direction),
    }
  }
  if (mode < 1.5) {
    return {
      progress,
      from: camera(focus, 1 + 0.34 * lift, 0.045 * lift * direction, -0.04 * lift, 6 * lift * direction),
      to: camera(focus, 1 + 0.30 * lift, -0.045 * lift * direction, 0.035 * lift, -6 * lift * direction),
    }
  }
  return {
    progress,
    from: camera(focus, 1 + 0.38 * exit, 0.025 * exit * direction, -0.02 * exit, 11 * exit * direction),
    to: camera(focus, 1 + 0.40 * entry, -0.055 * entry * direction, 0.025 * entry, -9 * entry * direction),
  }
}
