// The heading of the Update Center's package card for a plan the update helper made. The helper
// picks the pair for the Fedora release it qualified and names that release in the plan's host,
// so the card names it too, and a plan without one gets no number. Only the System page shows it,
// so it stays out of update-center.js, which the console loads before anything is shown.
export function helperPackageLabel(plan = {}) {
  const release = plan.host?.id === 'fedora' ? String(plan.host?.version_id || '') : ''
  return /^[1-9]\d*$/.test(release) ? `Fedora ${release} RPM Release Assets` : 'Fedora RPM Release Assets'
}
