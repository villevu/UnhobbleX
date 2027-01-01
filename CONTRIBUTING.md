# Contributing to UnhobbleX

Thanks for wanting to help. Test reports, bug reports and code are all welcome, and you don't need to write code to be useful.

## What helps most

- **Test reports:** a game, store edition or PC that isn't covered yet, including when everything simply works.
- **Bug reports:** crashes, games that aren't detected, and effects that look different from Original PhysX.
- **Small fixes:** one problem, with an explanation of how you checked it.
- **New PhysX builds:** the game and the exact version of a PhysX DLL that UnhobbleX doesn't recognize yet. Windows shows the version when you right-click the DLL and choose **Properties → Details**. Please don't upload the DLL itself.

For anything bigger, such as a new game, a new mode or a change to how the panel or loader works, please [open an issue](https://github.com/villevu/UnhobbleX/issues) first. The work may already be under way or not fit the project, and it's better to find out before you've written it.

## Reporting a problem

Check the [troubleshooting table](README.md#troubleshooting) first. Then include:

- UnhobbleX version, game, and store or edition
- CPU, graphics card and Windows version (or Proton version)
- the mode you were in, and whether it also happens in Original PhysX
- what you did, what happened, and any error text
- `physx_loader.log`, which is next to the installed loader

Logs and screenshots can contain folder paths and player names, so look them over before posting. Please don't upload game files or saves.

## Rules for code

- **UnhobbleX mode gives the same results as Original PhysX.** In the code this mode is called Exact: given the same input, its output must match the original bit for bit. Anything that changes physics or looks belongs in UnhobbleX+ or Max, never in Exact.
- **Unknown PhysX builds are left alone.** Only patch a build you have positively identified. Everything else stays on the original path.
- **No proprietary files.** Don't add NVIDIA SDK files, PhysX DLLs, game files or code copied from them.
- **Credit what you build on.** If you reuse code or a finding from another project, link it and check that its license allows it.
- **Keep it focused.** One topic per pull request, without unrelated cleanup or formatting.

Building and the source layout are covered in [DEVELOPMENT.md](DEVELOPMENT.md).

## Before you open a pull request

Build the project and run the [public checks](DEVELOPMENT.md#public-checks). They don't start or change any real games, and they don't cover the physics itself, so please also say what you tested by hand:

- **Which games you ran**, with the edition and PhysX build, and what you couldn't test.
- **For a change to Exact:** how you compared its output with the original.
- **For a speed claim:** the scene, hardware and settings, with several runs before and after the change. Frame rates vary a lot between fights, so use the same repeatable scene.

## AI policy

**How I use it:** UnhobbleX is written with the help of coding agents. I mostly use Claude, Codex and Gemini to help review pull requests, explore fixes and check each other's work. They can all miss the same mistake, so that doesn't replace testing. I'll try to check changes thoroughly myself before porting them.

**If you use it:** AI tools are welcome, as long as you:

- understand the code you submit and can answer questions about it
- test it yourself, and only report results you actually measured
- mention in the pull request if AI wrote a significant part of it

## What happens to your pull request

UnhobbleX is developed in a private repository, and this public one is updated from it. Pull requests are therefore **not merged with GitHub's merge button**, because the next update would overwrite them. Instead:

1. I review the pull request here, and may ask for changes.
2. If I accept it, I port it into the private repository. I may adapt it or take only part of it.
3. The change appears here with the next update. You're credited as a co-author on that commit.
4. I close the pull request with a link to the commit. GitHub shows it as "Closed" rather than "Merged", but your work is in.

If I don't take a change, I'll close the pull request and say why. Reviews can take a while, especially for large changes that need testing in several games.

The co-author credit uses the email on your commits, which is then public. To keep it private, commit with your [GitHub noreply address](https://docs.github.com/en/account-and-profile/setting-up-and-managing-your-personal-account-on-github/managing-email-preferences/setting-your-commit-email-address).

By opening a pull request, you agree that your contribution is released under the project's [MIT license](LICENSE).
