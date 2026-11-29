// Previously distributed package manifests are immutable. Only these exact
// versions need new display names; new packages carry their own chosen title.
const oldHeroicTitle = ['Epic games in Heroic', 'Heroic']
const historicalTitles = new Map([
  ['f10f1095f1c073faeb9cd7cb8d3f008a3fce3e2a2f7d80db066fda1b232d55b0', oldHeroicTitle],
  ['327fc989f9c9ec0fb227532b188e8df7cedbe6d45a261f0017b8eb22780e90e9', oldHeroicTitle],
  ['eb41b7f912e45957e6f54ca5eace2ee2e0a6f765fd799faeb4ad96d27105531c', ['MAME machines', 'MAME Machines']],
  ['7476f83fbd07944c919910df47254da0b589a0908ba8d6ee67bd07cd3216ce41', ['Workshop shelf', 'Workshop Shelf']],
  ['7645cc4f3e1ecedb1931043e2ac566fc29ee1421f7803ef0ee992f992969361e', ['Launcher icons', 'Launcher Icons']],
  ['9bb91776af707b8e472035a34061fd68b974f9d9e55502128e3af168e39f9971', ['Library by source', 'Library by Source']],
  ['99a1a026e003306f5034fc8a4809afae309d99d6be3d242764f8c7e788818c38', ['Lutris games', 'Lutris']],
  ['338e5db243d8e26e0d87ff81eacaeb6ad009917acfaf94b54d2dac16f4227bb5', ['Library by category', 'Library by Category']],
])

export function pluginDisplayName(row) {
  const name = row.provider_name ?? row.name ?? ''
  const alias = historicalTitles.get(row.package_digest ?? row.digest ?? row.sha256)
  return alias && name === alias[0] ? alias[1] : name
}
