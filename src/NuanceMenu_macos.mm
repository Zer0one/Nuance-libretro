#import <Cocoa/Cocoa.h>

#include "NuanceMac.h"
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <unistd.h>

extern bool Load(const char* file);

void OpenMacGame()
{
  @autoreleasepool {
    NSOpenPanel* panel = [NSOpenPanel openPanel];
    panel.title = @"Open NUON Game";
    if ([panel runModal] == NSModalResponseOK && !Load(panel.URL.fileSystemRepresentation)) {
      NSAlert* alert = [[NSAlert alloc] init];
      alert.messageText = @"Nuance could not open this game.";
      alert.informativeText = panel.URL.lastPathComponent;
      [alert runModal];
    }
  }
}

@interface NuanceMenuActions : NSObject
- (void)openGame:(id)sender;
@end

@implementation NuanceMenuActions
- (void)openGame:(id)sender
{
  OpenMacGame();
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
  }
}
