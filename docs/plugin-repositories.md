# Plugin Repositories

On Linux, **Polaris Catalog** in Marketplace offers first-party plugins as soon as you open a new host. Open a card to see what the plugin can access and decide whether to install it.

A community repository adds plugins published by another person or group. You can add several repositories, including one on your own HTTPS server.

## Add a repository

1. Open **Marketplace → Plugin Repositories** on the Polaris host console.
2. Paste the publisher’s full HTTPS link to `index.json` and choose **Preview Repository**. Check the address and the list of plugins.
3. Choose **Add Repository**, then **Back to Marketplace**. The plugins appear in **Discover** with their repository address.
4. Choose **Review Plugin** to see the publisher, version and requested access. **Install Package** adds that version. **Grant Access** turns on its declared capabilities when you are ready.

Use **Installed** to manage plugins you already have. If two repositories publish the same plugin ID, their offers show their own addresses. The installed copy receives updates from its original repository. **Refresh** checks a repository for new offers. **Remove** takes that source out of Marketplace. You can keep using the plugins installed from it.

## Publish a repository

Use the Polaris plugin author kit to build a static catalog. Packages declare features that a compatible Polaris host understands. For example, a community tool can group Library entries by category.

You can get a working example directly from **Marketplace → Plugin Repositories → Publish Your Own Repository**. Download the index and package. Create a `packages/` folder beside `index.json` and put the downloaded package inside it, keeping its filename. Upload both to your HTTPS server and share the link to `index.json`. The same [example index](examples/community-repository/index.json) and package are included with this guide in the Polaris source tree.

Create a new source directory and save this example as `packages/my-library-categories.json`.

```json
{
  "api": 1,
  "id": "my-library-categories",
  "name": "My Library Categories",
  "version": "1.0.0",
  "kind": "tool",
  "publisher": "My Games Club",
  "group_by": "game-category"
}
```

In the same source directory, `repository.json` lists the packages to publish.

```json
{
  "version": "1.0.0",
  "packages": ["my-library-categories"]
}
```

From the author kit directory, build into a new output directory. In this example the source directory is `../club-source` and the output is `../club-export`.

```sh
python3 -B catalog.py build --source ../club-source --out ../club-export --read-only
```

Publish the generated `index.json` and `packages/` directory together on a static HTTPS server that your Polaris host can reach. Share the full index link, for example `https://games.example.org/club/index.json`. Each index entry identifies its exact package bytes. For an update, keep the plugin ID and publisher, increase its version, rebuild into a new directory, and upload the package objects before publishing the new index.
