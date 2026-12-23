#import <Cocoa/Cocoa.h>

#include "NuanceMac.h"
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <unistd.h>

extern bool Load(const char* file);

static void ShowAlert(NSString* message, NSString* information);

void OpenMacGame()
{
  @autoreleasepool {
    NSOpenPanel* panel = [NSOpenPanel openPanel];
    panel.title = @"Open NUON Game";
    if ([panel runModal] == NSModalResponseOK && !Load(panel.URL.fileSystemRepresentation))
      ShowAlert(@"Nuance could not open this game.", panel.URL.lastPathComponent);
  }
}

static void ShowAlert(NSString* message, NSString* information)
{
  NSAlert* alert = [[NSAlert alloc] init];
  alert.messageText = message;
  alert.informativeText = information;
  [alert runModal];
}

@interface NuanceMenuActions : NSObject <NSMenuDelegate>
- (void)openGame:(id)sender;
@end

@implementation NuanceMenuActions
- (void)openGame:(id)sender
{
  OpenMacGame();
}

- (void)toggleTray:(id)sender
{
  MacSetTrayOpen(!MacTrayOpen());
}

- (void)selectDisc:(NSMenuItem*)sender
{
  MacSelectDisc(unsigned(sender.tag));
}

- (void)loadNewDisc:(id)sender
{
  NSOpenPanel* panel = [NSOpenPanel openPanel];
  panel.title = @"Load New Disc";
  if ([panel runModal] == NSModalResponseOK && !MacLoadNewDisc(panel.URL.fileSystemRepresentation))
    ShowAlert(@"Not a disc for the player.", panel.URL.lastPathComponent);
}

// The Disc menu follows the player: Eject Disc or Insert Disc, and the disc on the open tray
- (void)menuNeedsUpdate:(NSMenu*)menu
{
  [menu removeAllItems];
  const bool available = MacTrayAvailable();
  const bool open = MacTrayOpen();
  NSMenuItem* tray = [menu addItemWithTitle:open ? @"Insert Disc" : @"Eject Disc"
    action:@selector(toggleTray:) keyEquivalent:@""];
  tray.target = self;
  tray.enabled = available;

  NSMenu* discs = [[NSMenu alloc] initWithTitle:@"Current Disc"];
  discs.autoenablesItems = NO;
  const unsigned count = MacDiscCount();
  const unsigned current = MacDiscIndex();
  for (unsigned index = 0; index <= count; ++index) {
    NSString* title = index < count
      ? [NSString stringWithUTF8String:MacDiscLabel(index).c_str()] : @"No Disc";
    NSMenuItem* item = [discs addItemWithTitle:title action:@selector(selectDisc:) keyEquivalent:@""];
    item.target = self;
    item.tag = index;
    item.state = available && index == current ? NSControlStateValueOn : NSControlStateValueOff;
    item.enabled = open;
  }
  NSMenuItem* currentItem = [menu addItemWithTitle:@"Current Disc" action:nil keyEquivalent:@""];
  currentItem.submenu = discs;
  currentItem.enabled = available;

  NSMenuItem* load = [menu addItemWithTitle:@"Load New Disc…"
    action:@selector(loadNewDisc:) keyEquivalent:@""];
  load.target = self;
  load.enabled = available;
}
@end

static NuanceMenuActions* menuActions;

std::string MacResourceFile(const char* name)
{
  @autoreleasepool {
    NSURL* url = [NSBundle.mainBundle.resourceURL URLByAppendingPathComponent:
      [NSString stringWithUTF8String:name]];
    return url ? url.fileSystemRepresentation : "";
  }
}

bool PrepareMacDataDirectory()
{
  std::filesystem::path dataDirectory;
  if (const char* overridePath = getenv("NUANCE_DATA_DIR"); overridePath && *overridePath) {
    dataDirectory = overridePath;
  } else {
    @autoreleasepool {
      NSURL* support = [NSFileManager.defaultManager URLForDirectory:NSApplicationSupportDirectory
        inDomain:NSUserDomainMask appropriateForURL:nil create:NO error:nil];
      NSURL* data = [support URLByAppendingPathComponent:@"Nuance" isDirectory:YES];
      if (data)
        dataDirectory = data.fileSystemRepresentation;
    }
  }
  std::error_code error;
  if (!dataDirectory.empty())
    std::filesystem::create_directories(dataDirectory, error);
  if (error || dataDirectory.empty() || chdir(dataDirectory.c_str()) != 0) {
    fprintf(stderr, "Could not access the Nuance data directory: %s\n", dataDirectory.c_str());
    return false;
  }
  return true;
}

void InstallMacOpenMenu()
{
  @autoreleasepool {
    menuActions = [[NuanceMenuActions alloc] init];
    NSMenu* fileMenu = [[NSMenu alloc] initWithTitle:@"File"];
    NSMenuItem* openItem = [fileMenu addItemWithTitle:@"Open Game…"
      action:@selector(openGame:) keyEquivalent:@"o"];
    openItem.target = menuActions;
    NSMenuItem* fileItem = [[NSMenuItem alloc] initWithTitle:@"File" action:nil keyEquivalent:@""];
    fileItem.submenu = fileMenu;
    [NSApp.mainMenu insertItem:fileItem atIndex:MIN(1, NSApp.mainMenu.numberOfItems)];
    // The Disc menu after File (MacTrayAvailable)
    NSMenu* discMenu = [[NSMenu alloc] initWithTitle:@"Disc"];
    discMenu.autoenablesItems = NO;
    discMenu.delegate = menuActions;
    [menuActions menuNeedsUpdate:discMenu];
    NSMenuItem* discItem = [[NSMenuItem alloc] initWithTitle:@"Disc" action:nil keyEquivalent:@""];
    discItem.submenu = discMenu;
    [NSApp.mainMenu insertItem:discItem atIndex:MIN(2, NSApp.mainMenu.numberOfItems)];
  }
}
