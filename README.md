# LeviLamina Mod Template

## References

For detailed instructions, see the [LeviLamina Documentation](https://docs.levimc.org/LeviLamina/developer_guides/tutorials/create_your_first_mod/)

## Release checklist

Before publishing a release, check the following items.

- Update `version` in `tooth.json`.
- Make sure the Git tag uses the format `v<version>`, for example `v1.0.0`.
- Update the Tooth display name, description, and avatar URL when they still contain template values.
- Build both the server and client variants when both variants are intended to be distributed.
- Confirm that the LeviLamina dependency range in `tooth.json` matches the version resolved by xmake. CI runs `scripts/check-tooth-version.ps1` for both variants.
- Confirm that the generated archive names match the URLs configured in `tooth.json`.
- Review the generated files under `bin/` and remove files that should not be distributed.

The release workflow validates the tag and Tooth version before creating the archives.

## License

CC0-1.0 © LeviMC (LiteLDev)
