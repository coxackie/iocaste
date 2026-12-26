//! Optional test adapter only: give Ersa's document API the same edit command.
use ersa::notebook::Notebook;

fn main() -> Result<(), Box<dyn std::error::Error>> {
    let args: Vec<_> = std::env::args().collect();
    assert_eq!(args.len(), 6);
    assert_eq!(args[1], "edit");
    let mut book = Notebook::open(&args[2])?;
    book.set_source(args[3].parse()?, args[4].as_str())?;
    book.save_as(&args[5])?;
    Ok(())
}
