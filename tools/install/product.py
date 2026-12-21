"""The names the installer and the installed game go by. The one place to change them
(with recomp/runtime/product.h, which holds the same names for the game itself).

Used by make_package.py (Setup.exe, README) and build_from_game.py (the game's exe name and version details).
"""
PRODUCT = "ReNight"                        # the PC version's own name: Setup title, shortcuts, install folder
FILE_NAME = "ReNight"                      # the same without spaces, for file names (the exe, the Setup download)
GAME = "Evil Night"                        # the arcade game it runs
EXE = FILE_NAME + ".exe"
VERSION = "0.1.3"
PUBLISHER = "QuietClubGames"
DESCRIPTION = "%s (%s PC port)" % (PRODUCT, GAME)
COPYRIGHT = "%s code: see the licenses folder. %s is a trademark of its owners." % (PRODUCT, GAME)
